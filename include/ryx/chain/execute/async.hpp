#ifndef RYX_CHAIN_EXECUTE_ASYNC_HPP
#define RYX_CHAIN_EXECUTE_ASYNC_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/execute/frames.hpp"
#include "ryx/chain/execute/route.hpp"
#include "ryx/chain/execute/sync.hpp"
#include "ryx/chain/match.hpp"
#include "ryx/chain/stage.hpp"
#include "ryx/task.hpp"
#include "ryx/task_output.hpp"

#include <array>
#include <coroutine>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <class Tail, class Terminal, class ContextRef, class Faults,
          bool InlineSuccess>
struct AsyncRun
{
  using Output = typename Terminal::Output;
  using Stages =
      ChainFrame<Tail, typename Terminal::OnFailure, ContextRef, InlineSuccess>;
  static constexpr bool AWAITS_FAILURE = Stages::AWAITS_FAILURE;

  Tail& tail;
  [[no_unique_address]] ContextRef context;
  [[no_unique_address]] Stages stages;
  AsyncFailure<Terminal, Faults> failure;

  template <std::size_t I> auto locate()
  {
    return stages.template locate<I>(ChainScope{.tail = tail, .context = context});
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
    if constexpr (Begin != End) {
      if (!awaited) {
        return false;
      }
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

// stop at the last root operation that can suspend. Nested async chains
// remain the same, since later stages may borrow their state.
template <class Tail> struct NoSuffix
{
  using Prefix = Tail;
  static constexpr std::size_t BYTES = 0;
};

template <class Tail, class OnFailure, class ContextRef>
struct SyncSuffix : NoSuffix<Tail>
{
};

template <class Previous, class Operation, class OnFailure, class ContextRef>
  requires(!Operation::ASYNC)
struct SyncSuffix<Stage<Previous, Operation>, OnFailure, ContextRef>
{
  using Earlier = SyncSuffix<Previous, OnFailure, ContextRef>;
  using Prefix = typename Earlier::Prefix;
  static constexpr std::size_t BYTES =
      Earlier::BYTES + sizeof(StageFrame<Operation, OnFailure, ContextRef>);
};

template <class Prefix, class Tail> Prefix& _prefix(Tail& tail)
{
  if constexpr (std::is_same_v<Prefix, Tail>) {
    return tail;
  }
  else {
    return _prefix<Prefix>(tail.previous);
  }
}

struct AsyncExecutor
{
  template <class R, class Chain, class OnValue, class OnFailure>
  static task<R> run(Chain&& chain, Terminal<OnValue, OnFailure>&& terminal)
  {
    using Binding = AsyncTerminal<R, OnValue, OnFailure>;
    using Faults = typename AsyncFaults<OnFailure, typename Chain::Failures>::Type;
    using Tail = typename Chain::LastStage;
    using Context = typename Chain::RootContext;
    using Success = std::invoke_result_t<OnValue&, typename Tail::Value&>;
    constexpr bool INLINE_SUCCESS = !CompletionOf<Success>::ASYNC;
    using Suffix =
        std::conditional_t<INLINE_SUCCESS && Tail::ASYNC &&
                               std::is_same_v<Faults, NoFaults>,
                           SyncSuffix<Tail, OnFailure, Context>, NoSuffix<Tail>>;
    // budget retained payload bytes, rather than each slot alone.
    constexpr bool LOCAL_SUFFIX = Suffix::BYTES != 0 && Suffix::BYTES <= 4096;
    using Prefix = std::conditional_t<LOCAL_SUFFIX, typename Suffix::Prefix, Tail>;
    using Run = AsyncRun<Prefix, Binding, Context, Faults,
                         INLINE_SUCCESS && !LOCAL_SUFFIX>;
    constexpr auto BOUNDARIES =
        _boundaries<Run>(std::make_index_sequence<Run::Stages::COUNT>{});
    return [&]<std::size_t... B>(
               [[maybe_unused]] std::index_sequence<B...> boundaries) {
      return _execute<Run, Prefix, INLINE_SUCCESS, BOUNDARIES, B...>(
          std::forward<Chain>(chain), Binding(std::move(terminal)));
    }(std::make_index_sequence<BOUNDARIES.size()>{});
  }

private:
  template <class Run, std::size_t... I>
  static consteval auto _boundaries(std::index_sequence<I...>)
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

  template <class Run, class Prefix, bool InlineSuccess, auto Boundaries,
            std::size_t... B, class Chain, class Binding>
  static task<typename Run::Output> _execute(Chain chain, Binding terminal)
  {
    using R = typename Run::Output;
    Run run{
        .tail = _prefix<Prefix>(chain._tail),
        .context = _root_context(chain),
        .stages = {},
        .failure = {.terminal = terminal, .faults = {}, .pending = {}}
    };

    // GCC 14 miscompiles an await fold combined with the suffix condition /
    // finish the fold before executing the synchronous suffix
    const bool completed =
        (co_await StageAwaiter<Run, _begin<Boundaries, B>(), Boundaries[B]>{run} &&
         ...);
    if (completed &&
        _sync_range<Run, _begin<Boundaries, sizeof...(B)>(), Run::Stages::COUNT>(
            run))
    {
      if constexpr (!std::is_same_v<Prefix, typename Chain::LastStage>) {
        terminal.complete([&]() -> R {
          return SyncExecutor::resume<R, Prefix::COUNT>(
              chain._tail,
              SyncRoute{.on_value = terminal.on_value,
                        .on_failure = terminal.on_failure,
                        .context = run.context},
              run.stages.value());
        });
      }
      else if constexpr (!InlineSuccess) {
        co_return co_await terminal.on_value(run.stages.value());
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
    return _extend_context(chain._frames, NoContext{});
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_ASYNC_HPP
