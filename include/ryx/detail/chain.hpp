#ifndef RYX_DETAIL_CHAIN_HPP
#define RYX_DETAIL_CHAIN_HPP

#include "ryx/detail/dispatch.hpp"
#include "ryx/detail/stage.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <concepts>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ryx::detail {

template <class T> struct Completion
{
  using Value = T;
  static constexpr bool ASYNC = false;
};

template <class T> struct Completion<task<T>>
{
  using Value = T;
  static constexpr bool ASYNC = true;
};

template <class T> using CompletionOf = Completion<std::remove_cvref_t<T>>;

template <class Success, class... Errors> struct MatchOutput
{
  using Value = typename CompletionOf<Success>::Value;
  static constexpr bool ASYNC =
      CompletionOf<Success>::ASYNC || (CompletionOf<Errors>::ASYNC || ...);
  static_assert((std::same_as<Value, typename CompletionOf<Errors>::Value> && ...),
                "ryx match arms must return the same type");
};

template <class Input, class Ok, class Dispatch, class... Faults>
auto _match_output(Tags<Faults...>)
    -> MatchOutput<decltype(_invoke(std::declval<Ok&>(), std::declval<Input&>())),
                   std::invoke_result_t<Dispatch&, Faults&>...>;

template <class Fn, class Input>
auto _await_handler(Fn& fn, Input& input)
    -> task<typename CompletionOf<std::invoke_result_t<Fn&, Input&>>::Value>
{
  if constexpr (CompletionOf<std::invoke_result_t<Fn&, Input&>>::ASYNC) {
    co_return co_await std::invoke(fn, input);
  }
  else {
    co_return std::invoke(fn, input);
  }
}

template <class Pipeline> class Chain
{
public:
  using Value = typename Pipeline::Value;
  using Failures = typename Pipeline::Failures;
  static constexpr bool ASYNC = Pipeline::ASYNC;
  using Payload =
      std::conditional_t<std::is_same_v<Value, Slot<void>>, void, Value>;
  using Outcome = typename Failures::template Outcome<Payload>;

private:
  Pipeline _pipeline;
  std::vector<std::string> _ctx;

public:
  explicit Chain(Pipeline pipeline, std::vector<std::string> frames = {})
      : _pipeline(std::move(pipeline))
      , _ctx(std::move(frames))
  {
  }

  template <FixedString Tag, class Fn> [[nodiscard]] auto and_then(Fn&& fn) &&
  {
    return _append(Tagged<Tag, std::decay_t<Fn>, Value>{std::forward<Fn>(fn)});
  }

  template <class Fn> [[nodiscard]] auto and_then(Fn&& fn) &&
  {
    return _append(Nested<std::decay_t<Fn>, Value>{std::forward<Fn>(fn)});
  }

  [[nodiscard]] Chain ctx(std::string_view text) &&
  {
    _ctx.emplace_back(text);
    return std::move(*this);
  }

  [[nodiscard]] explicit operator Outcome() &&
    requires(!ASYNC)
  {
    return _into_outcome();
  }

  [[nodiscard]] auto operator co_await() &&
    requires ASYNC
  {
    return _into_outcome().operator co_await();
  }

  template <class Ok, class... Arms> auto match(Ok ok, Arms... arms) &&
  {
    constexpr bool COVERED = Failures::template COVERS<Arms...>;
    static_assert(COVERED, "ryx match requires exactly one on arm per tag");
    if constexpr (COVERED) {
      using Handlers = Dispatch<Arms...>;
      using Output = decltype(_match_output<Value, Ok, Handlers>(Failures{}));

      auto success = [fn = std::move(ok)](Value& value) mutable -> decltype(auto) {
        return _invoke(fn, value);
      };
      auto error = [dispatch = Handlers{std::move(arms)...}](
                       auto& failure) mutable -> decltype(auto) {
        return dispatch(failure);
      };
      return _finish<typename Output::Value, Output::ASYNC>(
          Terminal{std::move(success), std::move(error)});
    }
  }

  template <class R, class Pass, class Error>
  R execute_sync(Route<Pass, Error> route)
  {
    auto error = _attach_ctx(route.error);
    return _pipeline.template sync<R>(Route{std::move(route.success), error});
  }

  template <class R, class Pass, class Error>
  task<R> execute_async(Route<Pass, Error> route)
  {
    auto error = _attach_ctx(route.error);
    co_return co_await _pipeline.template async<R>(
        Route{std::move(route.success), error});
  }

private:
  auto _into_outcome()
  {
    auto success = [](Value& value) -> Outcome {
      if constexpr (std::is_void_v<Payload>) {
        return ok();
      }
      else {
        return Outcome(std::in_place, std::move(value));
      }
    };

    auto error = []<class Fault>(Fault& failure) -> Outcome {
      return Outcome(std::unexpect, std::move(failure));
    };
    return _finish<Outcome>(Terminal{success, error});
  }

  template <class Operation> auto _append(Operation operation)
  {
    using Next = Stage<Pipeline, Operation>;
    return Chain<Next>(Next{std::move(_pipeline), std::move(operation)},
                       std::move(_ctx));
  }

  template <class Error> auto _attach_ctx(Error& error)
  {
    return [this, &error](auto& failure) -> decltype(auto) {
      failure.ctx.insert(failure.ctx.begin(), _ctx.begin(), _ctx.end());
      return error(failure);
    };
  }

  template <class R, bool AsyncHandlers = false, class Success, class Error>
  auto _finish(Terminal<Success, Error> terminal)
  {
    if constexpr (ASYNC || AsyncHandlers) {
      return _finish_async<R>(std::move(*this), std::move(terminal));
    }
    else {
      return execute_sync<R>(Route{std::move(terminal.success), terminal.error});
    }
  }

  template <class R, class Success, class Error>
  static task<R> _finish_async(Chain chain, Terminal<Success, Error> terminal)
  {
    auto success = [&terminal](Value& value) {
      return _await_handler(terminal.success, value);
    };
    auto error = [&terminal](auto& failure) {
      return _await_handler(terminal.error, failure);
    };
    co_return co_await chain.template execute_async<R>(Route{success, error});
  }
};

} // namespace ryx::detail

#endif // RYX_DETAIL_CHAIN_HPP
