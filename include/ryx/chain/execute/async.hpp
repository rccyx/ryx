#ifndef RYX_CHAIN_EXECUTE_ASYNC_HPP
#define RYX_CHAIN_EXECUTE_ASYNC_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/execute/frames.hpp"
#include "ryx/chain/execute/held.hpp"
#include "ryx/chain/match.hpp"
#include "ryx/task.hpp"

#include <coroutine>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <class R, class OnFailure, bool AsyncArms> struct AsyncFailure
{
  OnFailure& on_failure;
  [[no_unique_address]] TaskOutput<R> output;
  [[no_unique_address]] std::conditional_t<AsyncArms, std::optional<task<R>>,
                                           Empty> pending;

  template <class Fault> void capture(Fault& failure)
  {
    if constexpr (CompletionOf<std::invoke_result_t<OnFailure&, Fault&>>::ASYNC) {
      pending.emplace(on_failure(failure));
    }
    else if constexpr (std::is_void_v<R>) {
      on_failure(failure);
    }
    else {
      output.return_value(on_failure(failure));
    }
  }
};

template <class Tail, class R, class OnFailure, bool AsyncArms> struct AsyncRun
{
  ChainScope<Tail> scope;
  ChainFrame<Tail, OnFailure> stages;
  AsyncFailure<R, OnFailure, AsyncArms> failure;

  template <std::size_t I> auto locate()
  {
    return stages.template locate<I>(scope);
  }
};

template <class Run, std::size_t I>
using FrameAt = std::remove_reference_t<
    decltype(std::declval<Run&>().template locate<I>().frame)>;

template <class Run, std::size_t I, bool Async = FrameAt<Run, I>::ASYNC>
struct StageAwaiter
{
  Run& run;

  [[nodiscard]] bool await_ready() const noexcept
  {
    return true;
  }

  void
  await_suspend([[maybe_unused]] std::coroutine_handle<> parent) const noexcept
  {
  }

  bool await_resume()
  {
    auto stage = run.template locate<I>();
    return stage.frame.run(stage.call, run.failure);
  }
};

template <class Run, std::size_t I> struct StageAwaiter<Run, I, true>
{
  using Awaiter = decltype(std::declval<typename FrameAt<Run, I>::Return>()
                               .operator co_await());

  Run& run;
  Held<Awaiter> awaited{};

  bool await_ready()
  {
    awaited.construct([&] {
      return run.template locate<I>().call.invoke().operator co_await();
    });
    return awaited.get().await_ready();
  }

  auto await_suspend(std::coroutine_handle<> parent)
  {
    return awaited.get().await_suspend(parent);
  }

  bool await_resume()
  {
    auto stage = run.template locate<I>();
    stage.frame.returned.construct([&] { return awaited.get().await_resume(); });
    awaited.reset();
    return stage.frame.finish(stage.call.context, run.failure);
  }
};

template <class Indices> struct AsyncExecutor;

template <std::size_t... I> struct AsyncExecutor<std::index_sequence<I...>>
{
  template <class R, bool AsyncArms, class Chain, class OnValue, class OnFailure>
  static task<R> run(Chain chain, Terminal<OnValue, OnFailure> terminal)
  {
    const auto context = _root_context(chain);
    const Context* frames = nullptr;
    if constexpr (Chain::HAS_CONTEXT) {
      frames = &context;
    }

    using Run = AsyncRun<typename Chain::LastStage, R, OnFailure, AsyncArms>;
    Run run{
        .scope = {.tail = chain._tail, .context = frames},
        .stages = {},
        .failure = {.on_failure = terminal.on_failure,
                  .output = {},
                  .pending = {}}
    };

    // a later awaiter can only find its input after the previous stage completes.
    if ((co_await StageAwaiter<Run, I>{run} && ...)) {
      using Return = std::invoke_result_t<OnValue&, typename Chain::Value&>;
      if constexpr (CompletionOf<Return>::ASYNC) {
        co_return co_await terminal.on_value(run.stages.value());
      }
      else {
        co_return terminal.on_value(run.stages.value());
      }
    }
    if constexpr (AsyncArms) {
      if (run.failure.pending) {
        co_return co_await std::move(*run.failure.pending);
      }
    }
    co_return run.failure.output.take();
  }

private:
  template <class Chain> static auto _root_context(Chain& chain)
  {
    if constexpr (Chain::HAS_CONTEXT) {
      return Context{.frames = chain._frames, .parent = nullptr};
    }
    else {
      return Empty{};
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_ASYNC_HPP
