#ifndef RYX_DETAIL_STAGE_HPP
#define RYX_DETAIL_STAGE_HPP

#include "ryx/detail/dispatch.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <expected>
#include <utility>

namespace ryx::detail {

template <class T> struct Expected;

template <class T, class E> struct Expected<std::expected<T, E>>
{
  using Value = Slot<T>;
  using Payload = T;
  using Error = E;
  static constexpr bool ASYNC = false;
};

template <class T, class E>
struct Expected<Result<T, E>> : Expected<std::expected<T, E>>
{
};

template <class T> struct Expected<task<T>> : Expected<T>
{
  static constexpr bool ASYNC = true;
};

struct Start
{
  using Value = Slot<void>;
  using Failures = Tags<>;
  static constexpr bool ASYNC = false;

  template <class R, class Pass, class Error> R sync(Route<Pass, Error> route)
  {
    return route.success(UNIT);
  }

  template <class R, class Pass, class Error>
  task<R> async(Route<Pass, Error> route)
  {
    return route.success(UNIT);
  }
};

template <FixedString Tag, class Fn, class Input> struct Tagged
{
  using Return = decltype(_invoke(std::declval<Fn&>(), std::declval<Input&>()));
  using Output = Expected<Return>;
  using Value = typename Output::Value;
  using Fault = Failure<Tag, typename Output::Error>;
  using Failures = Tags<Fault>;
  static constexpr bool ASYNC = Output::ASYNC;

  Fn fn;

  template <class R, class Pass, class Error>
  R sync(Input& input, Route<Pass, Error> route)
  {
    auto outcome = _invoke(fn, input);
    if (!outcome) {
      auto failure = _failure(outcome);
      return route.error(failure);
    }
    return route.success(_value<typename Output::Payload>(outcome));
  }

  template <class R, class Pass, class Error>
  task<R> async(Input& input, Route<Pass, Error> route)
  {
    if constexpr (ASYNC) {
      auto outcome = co_await _invoke(fn, input);
      co_return co_await _resume<R>(outcome, std::move(route));
    }
    else {
      auto outcome = _invoke(fn, input);
      co_return co_await _resume<R>(outcome, std::move(route));
    }
  }

private:
  template <class R, class Outcome, class Pass, class Error>
  static task<R> _resume(Outcome& outcome, Route<Pass, Error> route)
  {
    if (!outcome) {
      auto failure = _failure(outcome);
      co_return co_await route.error(failure);
    }
    co_return co_await route.success(_value<typename Output::Payload>(outcome));
  }

  template <class Outcome> static Fault _failure(Outcome& outcome)
  {
    return {.cause = std::move(outcome).error(), .ctx = {}};
  }
};

template <class Fn, class Input> struct Nested
{
  using Child = decltype(_invoke(std::declval<Fn&>(), std::declval<Input&>()));
  using Value = typename Child::Value;
  using Failures = typename Child::Failures;
  static constexpr bool ASYNC = Child::ASYNC;

  Fn fn;

  template <class R, class Pass, class Error>
  R sync(Input& input, Route<Pass, Error> route)
  {
    auto child = _invoke(fn, input);
    return child.template execute_sync<R>(std::move(route));
  }

  template <class R, class Pass, class Error>
  task<R> async(Input& input, Route<Pass, Error> route)
  {
    auto child = _invoke(fn, input);
    co_return co_await child.template execute_async<R>(std::move(route));
  }
};

template <class Previous, class Operation> struct Stage
{
  using Input = typename Previous::Value;
  using Value = typename Operation::Value;
  using Failures =
      decltype(Previous::Failures::append(typename Operation::Failures{}));
  static constexpr bool ASYNC = Previous::ASYNC || Operation::ASYNC;

  Previous previous;
  Operation operation;

  template <class R, class Pass, class Error> R sync(Route<Pass, Error> route)
  {
    auto next = [&](Input& input) -> R {
      return operation.template sync<R>(input, std::move(route));
    };
    // each stage stays on the stack until the terminal has used its value
    return previous.template sync<R>(Route{next, route.error});
  }

  template <class R, class Pass, class Error>
  task<R> async(Route<Pass, Error> route)
  {
    auto next = [&](Input& input) {
      return operation.template async<R>(input, std::move(route));
    };
    co_return co_await previous.template async<R>(Route{next, route.error});
  }
};

} // namespace ryx::detail

#endif // RYX_DETAIL_STAGE_HPP
