#ifndef RYX_CHAIN_EXECUTE_FRAMES_HPP
#define RYX_CHAIN_EXECUTE_FRAMES_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/execute/held.hpp"
#include "ryx/chain/stage.hpp"

#include <cstddef>
#include <type_traits>

namespace ryx::detail {

template <class Tail> struct ChainScope
{
  Tail& tail;
  const Context* context;
};

template <class Operation, class Input> struct StageCall
{
  Operation& operation;
  Input& input;
  const Context* context;

  [[nodiscard]] decltype(auto) invoke() const
  {
    return _invoke(operation.fn, input);
  }
};

template <class Frame, class Operation, class Input> struct LocatedStage
{
  Frame& frame;
  StageCall<Operation, Input> call;
};

template <class Tail, class OnFailure> struct ChainFrame;
template <class Operation, class OnFailure> struct StageFrame;

template <auto Tag, class Fn, class Input, auto Message, class OnFailure>
struct StageFrame<Tagged<Tag, Fn, Input, Message>, OnFailure>
{
  using Operation = Tagged<Tag, Fn, Input, Message>;
  using Return = typename Operation::Return;
  using Fault = typename Operation::Fault;
  static constexpr std::size_t COUNT = 1;
  static constexpr bool ASYNC = Operation::ASYNC;
  static constexpr bool AWAITS_FAILURE =
      CompletionOf<std::invoke_result_t<OnFailure&, Fault&>>::ASYNC;

  Held<typename CompletionOf<Return>::Value> returned;
  [[no_unique_address]] std::conditional_t<AWAITS_FAILURE, Held<Fault>, Empty>
      fault;

  typename Operation::Value& value()
  {
    return _payload<typename Operation::Payload>(returned.get());
  }

  template <std::size_t I> auto locate(const StageCall<Operation, Input>& call)
  {
    static_assert(I == 0);
    return LocatedStage{.frame = *this, .call = call};
  }

  template <class Failure> bool finish(const Context* context, Failure& failure)
  {
    if (returned.get()) {
      return true;
    }
    if constexpr (AWAITS_FAILURE) {
      fault.construct([&] { return Operation::failure(returned.get(), context); });
      failure.capture(fault.get());
    }
    else {
      auto tagged = Operation::failure(returned.get(), context);
      failure.capture(tagged);
    }
    return false;
  }

  template <class Failure>
  bool run(const StageCall<Operation, Input>& call, Failure& failure)
  {
    returned.construct([&] { return call.invoke(); });
    return finish(call.context, failure);
  }
};

template <class Fn, class Input, class OnFailure>
struct StageFrame<Nested<Fn, Input>, OnFailure>
{
  using Operation = Nested<Fn, Input>;
  using Child = typename Operation::Child;
  using Tail = typename Child::LastStage;
  static constexpr std::size_t COUNT = 1 + ChainFrame<Tail, OnFailure>::COUNT;
  static constexpr bool ASYNC = false;

  Held<Child> child;
  [[no_unique_address]] std::conditional_t<Child::HAS_CONTEXT, Held<Context>,
                                           Empty> context;
  // later stages can borrow from both the child chain and its context.
  ChainFrame<Tail, OnFailure> stages;

  typename Child::Value& value()
  {
    return stages.value();
  }

  template <std::size_t I> auto locate(const StageCall<Operation, Input>& call)
  {
    if constexpr (I == 0) {
      return LocatedStage{.frame = *this, .call = call};
    }
    else {
      const Context* child_context = call.context;
      if constexpr (Child::HAS_CONTEXT) {
        child_context = &context.get();
      }
      return stages.template locate<I - 1>(
          ChainScope{.tail = child.get()._tail, .context = child_context});
    }
  }

  template <class Failure>
  bool run(const StageCall<Operation, Input>& call,
           [[maybe_unused]] Failure& failure)
  {
    child.construct([&] { return call.invoke(); });
    if constexpr (Child::HAS_CONTEXT) {
      context.construct([&] {
        return Context{.frames = child.get()._frames, .parent = call.context};
      });
    }
    return true;
  }
};

template <class OnFailure> struct ChainFrame<Start, OnFailure>
{
  static constexpr std::size_t COUNT = 0;

  ValueSlot<void>& value()
  {
    return UNIT;
  }
};

template <class Previous, class Operation, class OnFailure>
struct ChainFrame<Stage<Previous, Operation>, OnFailure>
{
  using Earlier = ChainFrame<Previous, OnFailure>;
  using Current = StageFrame<Operation, OnFailure>;
  static constexpr std::size_t COUNT = Earlier::COUNT + Current::COUNT;

  [[no_unique_address]] Earlier previous;
  Current current;

  typename Operation::Value& value()
  {
    return current.value();
  }

  template <std::size_t I>
  auto locate(ChainScope<Stage<Previous, Operation>> scope)
  {
    if constexpr (I < Earlier::COUNT) {
      return previous.template locate<I>(
          ChainScope{.tail = scope.tail.previous, .context = scope.context});
    }
    else {
      return current.template locate<I - Earlier::COUNT>(
          StageCall{.operation = scope.tail.operation,
                    .input = previous.value(),
                    .context = scope.context});
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_FRAMES_HPP
