#ifndef RYX_DETAIL_STAGE_HPP
#define RYX_DETAIL_STAGE_HPP

#include "ryx/detail/dispatch.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <coroutine>
#include <expected>
#include <functional>
#include <type_traits>
#include <utility>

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

template <class Fn> struct ReadyCall
{
  [[no_unique_address]] Fn fn;

  [[nodiscard]] bool await_ready() const noexcept
  {
    return true;
  }
  void await_suspend([[maybe_unused]] std::coroutine_handle<> frame) const noexcept
  {
  }
  decltype(auto) await_resume()
  {
    return std::invoke(fn);
  }
};

template <class Fn> auto _await_call(Fn fn)
{
  if constexpr (CompletionOf<std::invoke_result_t<Fn&>>::ASYNC) {
    return std::invoke(fn);
  }
  else {
    return ReadyCall<Fn>{std::move(fn)};
  }
}

template <class T> struct StageOutput;

template <class T, class E> struct StageOutput<std::expected<T, E>>
{
  using Payload = T;
  using Error = E;
  static constexpr bool ASYNC = false;
};

template <class T, class E>
struct StageOutput<Result<T, E>> : StageOutput<std::expected<T, E>>
{
};

template <class T> struct StageOutput<task<T>> : StageOutput<T>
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

  template <class R, bool AsyncTerminal, class Pass, class Error>
  auto bind_async(Pass pass, [[maybe_unused]] Error& error)
  {
    return pass;
  }
};

template <FixedString Tag, class Fn, class Input> struct Tagged
{
  using Return = decltype(_invoke(std::declval<Fn&>(), std::declval<Input&>()));
  using Output = StageOutput<Return>;
  using Payload = typename Output::Payload;
  using Value = Slot<Payload>;
  using Fault = Failure<Tag, typename Output::Error>;
  using Failures = Tags<Fault>;
  static constexpr bool ASYNC = Output::ASYNC;

  [[no_unique_address]] Fn fn;

  template <class R, class Pass, class Error>
  R sync(Input& input, Route<Pass, Error> route)
  {
    auto outcome = _invoke(fn, input);
    if (outcome) {
      return route.success(_value<Payload>(outcome));
    }
    auto failure = _failure(outcome);
    return route.error(failure);
  }

  template <class R, class Pass, class Error, bool AsyncTerminal>
  task<R> async(Input& input, Route<Pass, Error, AsyncTerminal> route)
  {
    auto outcome = co_await _await_call([&] { return _invoke(fn, input); });
    if (outcome) {
      co_return co_await _await_call([&]() -> decltype(auto) {
        return route.success(_value<Payload>(outcome));
      });
    }
    auto failure = _failure(outcome);
    co_return co_await _await_call(
        [&]() -> decltype(auto) { return route.error(failure); });
  }

private:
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

  [[no_unique_address]] Fn fn;

  template <class R, class Pass, class Error>
  R sync(Input& input, Route<Pass, Error> route)
  {
    auto child = _invoke(fn, input);
    return child.template execute_sync<R>(std::move(route));
  }

  template <class R, class Pass, class Error, bool AsyncTerminal>
  task<R> async(Input& input, Route<Pass, Error, AsyncTerminal> route)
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

  [[no_unique_address]] Previous previous;
  [[no_unique_address]] Operation operation;

  template <class R, class Pass, class Error> R sync(Route<Pass, Error> route)
  {
    auto next = [&](Input& input) -> R {
      return operation.template sync<R>(input, std::move(route));
    };
    // each stage stays on the stack until the terminal has used its value
    return previous.template sync<R>(Route{next, route.error});
  }

  template <class R, bool AsyncTerminal, class Pass, class Error>
  auto bind_async(Pass pass, Error& error)
  {
    auto next = [this, &error, tail = std::move(pass)](Input& input) mutable {
      // the executor keeps the suffix alive across suspension
      const Route<decltype(std::ref(tail)), Error, AsyncTerminal> route{
          std::ref(tail), error};
      if constexpr (Operation::ASYNC || AsyncTerminal ||
                    CompletionOf<std::invoke_result_t<Pass&, Value&>>::ASYNC)
      {
        return operation.template async<R>(input, route);
      }
      else {
        return operation.template sync<R>(input, route);
      }
    };
    return previous.template bind_async<R, AsyncTerminal>(std::move(next), error);
  }
};

} // namespace ryx::detail

#endif // RYX_DETAIL_STAGE_HPP
