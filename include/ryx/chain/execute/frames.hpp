#ifndef RYX_CHAIN_EXECUTE_FRAMES_HPP
#define RYX_CHAIN_EXECUTE_FRAMES_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/stage.hpp"
#include "ryx/held.hpp"

#include <cstddef>
#include <type_traits>

namespace ryx::detail {

template <class Tail, class ContextRef> struct ChainScope
{
  Tail& tail;
  [[no_unique_address]] ContextRef context;
};

template <class Operation, class Input, class ContextRef> struct StageCall
{
  Operation& operation;
  Input& input;
  [[no_unique_address]] ContextRef context;

  [[nodiscard]] decltype(auto) invoke() const
  {
    return _invoke(operation.fn, input);
  }
};

template <class Frame, class Call> struct LocatedStage
{
  Frame& frame;
  Call call;
};

template <class Failure, class ContextRef> struct FaultRoute
{
  [[no_unique_address]] ContextRef context;
  Failure& failure;
};

template <class Tail, class OnFailure> struct ChainFrame;
template <class Operation, class OnFailure> struct StageFrame;

template <auto Tag, class Fn, class Input, auto Message, class OnFailure>
struct StageFrame<Tagged<Tag, Fn, Input, Message>, OnFailure>
{
  using Operation = Tagged<Tag, Fn, Input, Message>;
  using Return = typename Operation::Return;
  using Fault = typename Operation::Fault;
  using Returned = typename CompletionOf<Return>::Value;
  static constexpr std::size_t COUNT = 1;
  static constexpr bool ASYNC = Operation::ASYNC;
  static constexpr bool AWAITS_FAILURE =
      CompletionOf<std::invoke_result_t<OnFailure&, Fault&>>::ASYNC;

  static constexpr bool RETAIN =
      !std::is_void_v<typename Operation::Payload> || AWAITS_FAILURE;

  struct NoValue
  {
  };

  struct NoFault
  {
  };

  [[no_unique_address]] std::conditional_t<RETAIN, Held<Returned>, NoValue>
      returned;
  [[no_unique_address]] std::conditional_t<AWAITS_FAILURE, Held<Fault>, NoFault>
      fault;

  typename Operation::Value& value()
  {
    if constexpr (std::is_void_v<typename Operation::Payload>) {
      return UNIT;
    }
    else {
      return _payload<typename Operation::Payload>(returned.get());
    }
  }

  template <std::size_t I, class ContextRef>
  auto locate(const StageCall<Operation, Input, ContextRef>& call)
  {
    static_assert(I == 0);
    return LocatedStage{.frame = *this, .call = call};
  }

  template <class Failure, class ContextRef>
  bool finish(Returned& outcome, FaultRoute<Failure, ContextRef> route)
  {
    if (outcome) {
      return true;
    }
    if constexpr (AWAITS_FAILURE) {
      fault.construct([&] { return Operation::failure(outcome, route.context); });
      route.failure.capture(fault.get());
    }
    else {
      auto tagged = Operation::failure(outcome, route.context);
      route.failure.capture(tagged);
    }
    return false;
  }

  template <class Failure, class ContextRef>
  bool run(const StageCall<Operation, Input, ContextRef>& call, Failure& failure)
  {
    const FaultRoute route{.context = call.context, .failure = failure};
    if constexpr (RETAIN) {
      returned.construct([&] { return call.invoke(); });
      return finish(returned.get(), route);
    }
    else {
      auto outcome = call.invoke();
      return finish(outcome, route);
    }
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
  static constexpr bool AWAITS_FAILURE =
      ChainFrame<Tail, OnFailure>::AWAITS_FAILURE;

  Held<Child> child;
  [[no_unique_address]] std::conditional_t<Child::HAS_CONTEXT, Held<Context>,
                                           Empty> context;
  // later stages can borrow from both the child chain and its context.
  [[no_unique_address]] ChainFrame<Tail, OnFailure> stages;

  typename Child::Value& value()
  {
    return stages.value();
  }

  template <std::size_t I, class ContextRef>
  auto locate(const StageCall<Operation, Input, ContextRef>& call)
  {
    if constexpr (I == 0) {
      return LocatedStage{.frame = *this, .call = call};
    }
    else {
      if constexpr (Child::HAS_CONTEXT) {
        return stages.template locate<I - 1>(
            ChainScope{.tail = child.get()._tail, .context = &context.get()});
      }
      else {
        return stages.template locate<I - 1>(
            ChainScope{.tail = child.get()._tail, .context = call.context});
      }
    }
  }

  template <class Failure, class ContextRef>
  bool run(const StageCall<Operation, Input, ContextRef>& call,
           [[maybe_unused]] Failure& failure)
  {
    child.construct([&] { return call.invoke(); });
    if constexpr (Child::HAS_CONTEXT) {
      context.construct([&] {
        return Context{.frames = child.get()._frames,
                       .parent = _context_pointer(call.context)};
      });
    }
    return true;
  }
};

template <class OnFailure> struct ChainFrame<Start, OnFailure>
{
  static constexpr std::size_t COUNT = 0;
  static constexpr bool AWAITS_FAILURE = false;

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
  static constexpr bool AWAITS_FAILURE =
      Earlier::AWAITS_FAILURE || Current::AWAITS_FAILURE;

  [[no_unique_address]] Current current;

  typename Operation::Value& value()
  {
    return current.value();
  }

  template <std::size_t I, class ContextRef>
  auto locate(ChainScope<Stage<Previous, Operation>, ContextRef> scope)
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
