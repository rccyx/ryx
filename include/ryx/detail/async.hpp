#ifndef RYX_DETAIL_ASYNC_HPP
#define RYX_DETAIL_ASYNC_HPP

#include "ryx/detail/context.hpp"
#include "ryx/detail/dispatch.hpp"
#include "ryx/detail/slot.hpp"
#include "ryx/detail/stage.hpp"
#include "ryx/task.hpp"

#include <cstddef>
#include <optional>
#include <type_traits>

namespace ryx::detail {

template <class Plan> struct Scope
{
  Plan& plan;
  const Context* context;
};

template <class Op, class Input> struct StepInput
{
  Op& operation;
  Input& input;
  const Context* context;
};

template <class State, class Op, class Input> struct StepRef
{
  State& state;
  StepInput<Op, Input> input;
};

template <class R, class Error, bool AsyncHandlers> struct AsyncTerminal
{
  Error& error;
  bool proceed = true;
  [[no_unique_address]] TaskReturn<R> output;
  [[no_unique_address]] std::conditional_t<AsyncHandlers, std::optional<task<R>>,
                                           Empty> pending;

  template <class Fault> void fail(Fault& failure)
  {
    proceed = false;
    if constexpr (CompletionOf<std::invoke_result_t<Error&, Fault&>>::ASYNC) {
      pending.emplace(error(failure));
    }
    else if constexpr (std::is_void_v<R>) {
      error(failure);
    }
    else {
      output.return_value(error(failure));
    }
  }
};

template <class Plan, class Error> struct Execution;
template <class Op, class Error> struct AsyncStep;

template <auto Tag, class Fn, class Input, auto Message, class Error>
struct AsyncStep<Tagged<Tag, Fn, Input, Message>, Error>
{
  using Op = Tagged<Tag, Fn, Input, Message>;
  using Return = typename Op::Return;
  using Fault = typename Op::Fault;
  static constexpr std::size_t COUNT = 1;
  static constexpr bool ASYNC = Op::ASYNC;
  static constexpr bool ASYNC_ERROR =
      CompletionOf<std::invoke_result_t<Error&, Fault&>>::ASYNC;

  Held<typename CompletionOf<Return>::Value> outcome;
  [[no_unique_address]] std::conditional_t<ASYNC_ERROR, Held<Fault>, Empty> fault;

  typename Op::Value& value()
  {
    return _value<typename Op::Payload>(outcome.get());
  }

  template <std::size_t I> auto locate(StepInput<Op, Input> input)
  {
    static_assert(I == 0);
    return StepRef{*this, input};
  }

  template <class Sink> bool finish(const Context* context, Sink& sink)
  {
    if (outcome.get()) {
      return true;
    }
    if constexpr (ASYNC_ERROR) {
      fault.construct([&] { return Op::failure(outcome.get(), context); });
      sink.fail(fault.get());
    }
    else {
      auto failure = Op::failure(outcome.get(), context);
      sink.fail(failure);
    }
    return false;
  }

  template <class Sink> bool run(StepInput<Op, Input> input, Sink& sink)
  {
    outcome.construct([&] { return _invoke(input.operation.fn, input.input); });
    return finish(input.context, sink);
  }
};

template <class Fn, class Input, class Error>
struct AsyncStep<Nested<Fn, Input>, Error>
{
  using Op = Nested<Fn, Input>;
  using Child = typename Op::Child;
  using Plan = typename Child::Plan;
  static constexpr std::size_t COUNT = 1 + Execution<Plan, Error>::COUNT;
  static constexpr bool ASYNC = false;

  Held<Child> child;
  [[no_unique_address]] std::conditional_t<Child::HAS_CONTEXT, Held<Context>,
                                           Empty> context;
  // execution can borrow both the child chain and its context.
  Execution<Plan, Error> execution;

  typename Child::Value& value()
  {
    return execution.value();
  }

  template <std::size_t I> auto locate(StepInput<Op, Input> input)
  {
    if constexpr (I == 0) {
      return StepRef{*this, input};
    }
    else {
      if constexpr (Child::HAS_CONTEXT) {
        input.context = &context.get();
      }
      return execution.template locate<I - 1>(
          Scope{child.get()._pipeline, input.context});
    }
  }

  template <class Sink>
  bool run(StepInput<Op, Input> input, [[maybe_unused]] Sink& sink)
  {
    child.construct([&] { return _invoke(input.operation.fn, input.input); });
    if constexpr (Child::HAS_CONTEXT) {
      context.construct([&] { return Context{child.get()._ctx, input.context}; });
    }
    return true;
  }
};

template <class Error> struct Execution<Start, Error>
{
  static constexpr std::size_t COUNT = 0;

  Slot<void>& value()
  {
    return UNIT;
  }
};

template <class Prev, class Op, class Error>
struct Execution<Stage<Prev, Op>, Error>
{
  static constexpr std::size_t COUNT =
      Execution<Prev, Error>::COUNT + AsyncStep<Op, Error>::COUNT;

  [[no_unique_address]] Execution<Prev, Error> previous;
  AsyncStep<Op, Error> current;

  typename Op::Value& value()
  {
    return current.value();
  }

  template <std::size_t I> auto locate(Scope<Stage<Prev, Op>> scope)
  {
    if constexpr (I < Execution<Prev, Error>::COUNT) {
      return previous.template locate<I>(
          Scope{scope.plan.previous, scope.context});
    }
    else {
      return current.template locate<I - Execution<Prev, Error>::COUNT>(
          StepInput{scope.plan.operation, previous.value(), scope.context});
    }
  }
};

} // namespace ryx::detail

#endif // RYX_DETAIL_ASYNC_HPP
