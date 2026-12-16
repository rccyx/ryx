#ifndef RYX_CHAIN_STAGE_HPP
#define RYX_CHAIN_STAGE_HPP

#include "ryx/attributes.hpp"
#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/tags.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <cstddef>
#include <expected>
#include <utility>

namespace ryx::detail {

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
  using Value = ValueSlot<void>;
  using Failures = Tags<>;
  static constexpr bool ASYNC = false;

  static constexpr std::size_t COUNT = 0;
};

template <FixedString Tag, class Fn, class Input, FixedString Message = "">
struct Tagged
{
  using Return = decltype(_invoke(std::declval<Fn&>(), std::declval<Input&>()));
  using Traits = StageOutput<Return>;
  using Payload = typename Traits::Payload;
  using Value = ValueSlot<Payload>;
  using Fault = Failure<Tag, typename Traits::Error, Message>;
  template <FixedString Text> using WithMessage = Tagged<Tag, Fn, Input, Text>;
  using Failures = Tags<Fault>;
  static constexpr bool ASYNC = Traits::ASYNC;

  RYX_NO_UNIQUE_ADDRESS Fn fn;

  template <class Scope>
  using ScopedFault = typename Fault::template WithContext<typename Scope::Values>;

  template <class Returned, class Scope>
  static ScopedFault<Scope> failure(Returned& returned, Scope context)
  {
    return {.cause = std::move(returned).error(), .ctx = context.take()};
  }
};

template <class Operation, class Returned, class Scope> struct FaultValue
{
  using Fault = typename Operation::template ScopedFault<Scope>;

  Returned& returned;
  RYX_NO_UNIQUE_ADDRESS Scope context;

  operator Fault() &&
  {
    return Operation::failure(returned, context);
  }
};

template <class Fn, class Input> struct Nested
{
  using Child = decltype(_invoke(std::declval<Fn&>(), std::declval<Input&>()));
  using Value = typename Child::Value;
  using Failures = typename Child::Failures;
  static constexpr bool ASYNC = Child::ASYNC;

  RYX_NO_UNIQUE_ADDRESS Fn fn;
};

template <class Previous, class Operation> struct Stage
{
  using Value = typename Operation::Value;
  using Failures =
      decltype(Previous::Failures::append(typename Operation::Failures{}));
  static constexpr bool ASYNC = Previous::ASYNC || Operation::ASYNC;
  static constexpr std::size_t COUNT = Previous::COUNT + 1;

  RYX_NO_UNIQUE_ADDRESS Previous previous;
  RYX_NO_UNIQUE_ADDRESS Operation operation;

  template <std::size_t I> decltype(auto) operation_at()
  {
    if constexpr (I == Previous::COUNT) {
      return (operation);
    }
    else {
      return previous.template operation_at<I>();
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_STAGE_HPP
