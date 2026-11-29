#ifndef RYX_DETAIL_STAGE_HPP
#define RYX_DETAIL_STAGE_HPP

#include "ryx/detail/context.hpp"
#include "ryx/detail/dispatch.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <cstddef>
#include <expected>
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

  static constexpr std::size_t COUNT = 0;
};

template <FixedString Tag, class Fn, class Input, FixedString Message = "">
struct Tagged
{
  using Return = decltype(_invoke(std::declval<Fn&>(), std::declval<Input&>()));
  using Output = StageOutput<Return>;
  using Payload = typename Output::Payload;
  using Value = Slot<Payload>;
  using Fault = Failure<Tag, typename Output::Error, Message>;
  template <FixedString Text> using Described = Tagged<Tag, Fn, Input, Text>;
  using Failures = Tags<Fault>;
  static constexpr bool ASYNC = Output::ASYNC;
  static constexpr bool NESTED = false;

  [[no_unique_address]] Fn fn;

  template <class Outcome>
  static Fault failure(Outcome& outcome, const Context* context)
  {
    return {.cause = std::move(outcome).error(), .ctx = _collect_context(context)};
  }
};

template <class Fn, class Input> struct Nested
{
  using Child = decltype(_invoke(std::declval<Fn&>(), std::declval<Input&>()));
  using Value = typename Child::Value;
  using Failures = typename Child::Failures;
  static constexpr bool ASYNC = Child::ASYNC;
  static constexpr bool NESTED = true;

  [[no_unique_address]] Fn fn;
};

template <class Previous, class Operation> struct Stage
{
  using Input = typename Previous::Value;
  using Value = typename Operation::Value;
  using Failures =
      decltype(Previous::Failures::append(typename Operation::Failures{}));
  static constexpr bool ASYNC = Previous::ASYNC || Operation::ASYNC;
  static constexpr std::size_t COUNT = Previous::COUNT + 1;

  [[no_unique_address]] Previous previous;
  [[no_unique_address]] Operation operation;

  template <std::size_t I> decltype(auto) at()
  {
    if constexpr (I == Previous::COUNT) {
      return (operation);
    }
    else {
      return previous.template at<I>();
    }
  }

  template <class R, std::size_t I = 0, class Current, class Pass, class Error>
  R sync(Current& input, Route<Pass, Error>& route)
  {
    if constexpr (I == COUNT) {
      return route.success(input);
    }
    else {
      return _sync_step<R, I>(input, route);
    }
  }

private:
  template <class R, std::size_t I, class Current, class Pass, class Error>
  R _sync_step(Current& input, Route<Pass, Error>& route)
  {
    auto& op = at<I>();
    using Op = std::remove_reference_t<decltype(op)>;
    if constexpr (Op::NESTED) {
      auto child = _invoke(op.fn, input);
      auto next = [&](auto& value) -> R {
        return sync<R, I + 1>(value, route);
      };
      return child.template execute_sync<R>(
          Route{next, route.error, route.context});
    }
    else {
      auto outcome = _invoke(op.fn, input);
      if (!outcome) {
        auto failure = Op::failure(outcome, route.context);
        return route.error(failure);
      }
      return sync<R, I + 1>(_value<typename Op::Payload>(outcome), route);
    }
  }
};

} // namespace ryx::detail

#endif // RYX_DETAIL_STAGE_HPP
