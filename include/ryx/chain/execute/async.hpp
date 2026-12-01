#ifndef RYX_CHAIN_EXECUTE_ASYNC_HPP
#define RYX_CHAIN_EXECUTE_ASYNC_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/execute/frames.hpp"
#include "ryx/chain/match.hpp"
#include "ryx/held.hpp"
#include "ryx/task.hpp"
#include "ryx/task_output.hpp"

#include <array>
#include <coroutine>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <class R, class ValueFn, class FailureFn>
struct AsyncTerminal : OutputLink<R>
{
  using Output = R;
  using OnFailure = FailureFn;

  [[no_unique_address]] ValueFn on_value;
  [[no_unique_address]] FailureFn on_failure;

  explicit AsyncTerminal(Terminal<ValueFn, FailureFn>&& terminal)
      : on_value(std::move(terminal.on_value))
      , on_failure(std::move(terminal.on_failure))
  {
  }

  template <class Fn, class Value> auto complete(Fn& fn, Value& value)
  {
    if constexpr (std::is_void_v<R>) {
      return fn(value);
    }
    else {
      return this->output->store([&]() -> decltype(auto) { return fn(value); });
    }
  }
};

template <class Terminal, bool AwaitsFailure> struct AsyncFailure
{
  using R = typename Terminal::Output;
  using OnFailure = typename Terminal::OnFailure;

  using Awaiter = decltype(std::declval<task<R>>().operator co_await());

  Terminal& terminal;
  [[no_unique_address]] std::conditional_t<AwaitsFailure, Awaiter, Empty> pending;

  template <class Fault> void capture(Fault& failure)
  {
    if constexpr (CompletionOf<std::invoke_result_t<OnFailure&, Fault&>>::ASYNC) {
      pending = terminal.on_failure(failure).operator co_await();
    }
    else {
      terminal.complete(terminal.on_failure, failure);
    }
  }
};

template <class Tail, class Terminal, bool HasContext> struct AsyncRun
{
  using Output = typename Terminal::Output;
  using Stages = ChainFrame<Tail, typename Terminal::OnFailure>;
  static constexpr bool AWAITS_FAILURE = Stages::AWAITS_FAILURE;

  Tail& tail;
  [[no_unique_address]] std::conditional_t<HasContext, Context, NoContext> context;
  [[no_unique_address]] Stages stages;
  AsyncFailure<Terminal, AWAITS_FAILURE> failure;

  template <std::size_t I> auto locate()
  {
    if constexpr (HasContext) {
      return stages.template locate<I>(
          ChainScope{.tail = tail, .context = &context});
    }
    else {
      return stages.template locate<I>(
          ChainScope{.tail = tail, .context = NoContext{}});
    }
  }
};

template <class Run, std::size_t I>
using FrameAt = std::remove_reference_t<
    decltype(std::declval<Run&>().template locate<I>().frame)>;

template <class Run, std::size_t Begin, std::size_t... Offset>
bool _sync_stages([[maybe_unused]] Run& run,
                  [[maybe_unused]] std::index_sequence<Offset...> offsets)
{
  return ([&] {
    auto stage = run.template locate<Begin + Offset>();
    return stage.frame.run(stage.call, run.failure);
  }() && ...);
}

template <class Run, std::size_t Begin, std::size_t End> bool _sync_range(Run& run)
{
  return _sync_stages<Run, Begin>(run, std::make_index_sequence<End - Begin>{});
}

template <class Run, std::size_t Begin, std::size_t End> struct StageAwaiter
{
  using Awaiter = decltype(std::declval<typename FrameAt<Run, End>::Return>()
                               .operator co_await());

  Run& run;
  Awaiter awaited{};

  bool await_ready()
  {
    if (!_sync_range<Run, Begin, End>(run)) {
      return true;
    }
    awaited = run.template locate<End>().call.invoke().operator co_await();
    return awaited.await_ready();
  }

  auto await_suspend(std::coroutine_handle<> parent)
  {
    return awaited.await_suspend(parent);
  }

  bool await_resume()
  {
    if (!awaited) {
      return false;
    }
    auto stage = run.template locate<End>();
    const FaultRoute route{.context = stage.call.context, .failure = run.failure};
    if constexpr (FrameAt<Run, End>::RETAIN) {
      stage.frame.returned.construct([&] { return awaited.await_resume(); });
      awaited.reset();
      return stage.frame.finish(stage.frame.returned.get(), route);
    }
    else {
      auto outcome = awaited.await_resume();
      awaited.reset();
      return stage.frame.finish(outcome, route);
    }
  }
};

template <class Indices> struct AsyncExecutor;

template <std::size_t... I> struct AsyncExecutor<std::index_sequence<I...>>
{
  template <class R, class Chain, class OnValue, class OnFailure>
  static task<R> run(Chain&& chain, Terminal<OnValue, OnFailure>&& terminal)
  {
    using Binding = AsyncTerminal<R, OnValue, OnFailure>;
    using Run = AsyncRun<typename Chain::LastStage, Binding, Chain::HAS_CONTEXT>;
    constexpr auto BOUNDARIES = _boundaries<Run>();
    return [&]<std::size_t... B>(
               [[maybe_unused]] std::index_sequence<B...> boundaries) {
      return _execute<Run, BOUNDARIES, B...>(std::forward<Chain>(chain),
                                             Binding(std::move(terminal)));
    }(std::make_index_sequence<BOUNDARIES.size()>{});
  }

private:
  template <class Run> static consteval auto _boundaries()
  {
    constexpr std::size_t COUNT =
        (std::size_t{0} + ... + static_cast<std::size_t>(FrameAt<Run, I>::ASYNC));
    constexpr std::array<bool, sizeof...(I)> ASYNC{FrameAt<Run, I>::ASYNC...};
    std::array<std::size_t, COUNT> indices{};
    std::size_t next = 0;
    for (const auto index : std::array<std::size_t, sizeof...(I)>{I...}) {
      if (ASYNC[index]) {
        indices[next++] = index;
      }
    }
    return indices;
  }

  template <auto Boundaries, std::size_t Index>
  static consteval std::size_t _begin()
  {
    if constexpr (Index == 0) {
      return 0;
    }
    else {
      return Boundaries[Index - 1] + 1;
    }
  }

  template <class Run, auto Boundaries, std::size_t... B, class Chain,
            class Binding>
  static task<typename Run::Output> _execute(Chain chain, Binding terminal)
  {
    using R = typename Run::Output;
    Run run{
        .tail = chain._tail,
        .context = _root_context(chain),
        .stages = {},
        .failure = {.terminal = terminal, .pending = {}}
    };

    // gcc 14 miscompiles an await fold combined with the suffix condition.
    // finish the fold before executing the synchronous suffix.
    const bool completed =
        (co_await StageAwaiter<Run, _begin<Boundaries, B>(), Boundaries[B]>{run} &&
         ...);
    if (completed &&
        _sync_range<Run, _begin<Boundaries, sizeof...(B)>(), sizeof...(I)>(run))
    {
      using Return = std::invoke_result_t<decltype(terminal.on_value)&,
                                          typename Chain::Value&>;
      if constexpr (CompletionOf<Return>::ASYNC) {
        co_return co_await terminal.on_value(run.stages.value());
      }
      else {
        co_return terminal.complete(terminal.on_value, run.stages.value());
      }
    }
    if constexpr (Run::AWAITS_FAILURE) {
      if (run.failure.pending) {
        co_return co_await run.failure.pending;
      }
    }
    if constexpr (std::is_void_v<R>) {
      co_return;
    }
    else {
      co_return typename TaskOutput<R>::Stored{};
    }
  }

  template <class Chain> static auto _root_context(Chain& chain)
  {
    if constexpr (Chain::HAS_CONTEXT) {
      return Context{.frames = chain._frames, .parent = nullptr};
    }
    else {
      return NoContext{};
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_ASYNC_HPP
