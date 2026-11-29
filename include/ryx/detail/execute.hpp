#ifndef RYX_DETAIL_EXECUTE_HPP
#define RYX_DETAIL_EXECUTE_HPP

#include "ryx/detail/async.hpp"
#include "ryx/detail/context.hpp"
#include "ryx/detail/dispatch.hpp"
#include "ryx/detail/slot.hpp"
#include "ryx/detail/stage.hpp"
#include "ryx/task.hpp"

#include <coroutine>
#include <cstddef>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <class Plan, class R, class Error, bool AsyncHandlers> struct AsyncRun
{
  Scope<Plan> scope;
  Execution<Plan, Error> execution;
  AsyncTerminal<R, Error, AsyncHandlers> sink;

  template <std::size_t I> auto locate()
  {
    return execution.template locate<I>(scope);
  }
};

template <class Run, std::size_t I>
using Located = std::remove_reference_t<
    decltype(std::declval<Run&>().template locate<I>().state)>;

template <class Run, std::size_t I, bool Async = Located<Run, I>::ASYNC>
struct StepAwaiter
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
    if (!run.sink.proceed) {
      return false;
    }
    auto step = run.template locate<I>();
    return step.state.run(step.input, run.sink);
  }
};

template <class Run, std::size_t I> struct StepAwaiter<Run, I, true>
{
  using Awaiter = decltype(std::declval<typename Located<Run, I>::Return>()
                               .operator co_await());

  Run& run;
  Held<Awaiter> awaited{};

  bool await_ready()
  {
    if (!run.sink.proceed) {
      return true;
    }
    awaited.construct([&] {
      auto step = run.template locate<I>();
      return _invoke(step.input.operation.fn, step.input.input)
          .operator co_await();
    });
    return awaited.get().await_ready();
  }

  auto await_suspend(std::coroutine_handle<> parent)
  {
    return awaited.get().await_suspend(parent);
  }

  bool await_resume()
  {
    if (!run.sink.proceed) {
      return false;
    }
    auto step = run.template locate<I>();
    step.state.outcome.construct([&] { return awaited.get().await_resume(); });
    awaited.reset();
    return step.state.finish(step.input.context, run.sink);
  }
};

template <class Indices> struct AsyncExecutor;

template <std::size_t... I> struct AsyncExecutor<std::index_sequence<I...>>
{
  template <class R, bool AsyncHandlers, class Chain, class Success, class Error>
  static task<R> run(Chain chain, Terminal<Success, Error> terminal)
  {
    const auto context = _root_context(chain);
    const Context* frames = nullptr;
    if constexpr (Chain::HAS_CONTEXT) {
      frames = &context;
    }
    using Run = AsyncRun<typename Chain::Plan, R, Error, AsyncHandlers>;
    Run run{
        .scope = {chain._pipeline, frames},
        .execution = {},
        .sink = {.error = terminal.error, .output = {}, .pending = {}}
    };

    // resolve each stage only on resume, never while preparing a later awaiter.
    if ((co_await StepAwaiter<Run, I>{run} && ...)) {
      using Return = std::invoke_result_t<Success&, typename Chain::Value&>;
      if constexpr (CompletionOf<Return>::ASYNC) {
        co_return co_await terminal.success(run.execution.value());
      }
      else {
        co_return terminal.success(run.execution.value());
      }
    }
    if constexpr (AsyncHandlers) {
      if (run.sink.pending) {
        co_return co_await std::move(*run.sink.pending);
      }
    }
    co_return run.sink.output.take();
  }

private:
  template <class Chain> static auto _root_context(Chain& chain)
  {
    if constexpr (Chain::HAS_CONTEXT) {
      return Context{chain._ctx, nullptr};
    }
    else {
      return Empty{};
    }
  }
};

} // namespace ryx::detail

#endif // RYX_DETAIL_EXECUTE_HPP
