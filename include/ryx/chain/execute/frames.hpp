#ifndef RYX_CHAIN_EXECUTE_FRAMES_HPP
#define RYX_CHAIN_EXECUTE_FRAMES_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/execute/sync.hpp"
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

template <class Tail, class OnFailure, class ContextRef, bool Terminal = false,
          bool LocalSuffix = false>
struct ChainFrame;
template <class Operation, class OnFailure, class ContextRef,
          bool Terminal = false, bool LocalSuffix = false>
struct StageFrame;

template <class Tail> struct NoSuffix
{
  using Prefix = Tail;
  static constexpr std::size_t BYTES = 0;
};

template <class Tail, class OnFailure, class ContextRef> struct SyncSuffix;

template <class Prefix, class Tail> Prefix& _prefix(Tail& tail)
{
  if constexpr (std::is_same_v<Prefix, Tail>) {
    return tail;
  }
  else {
    return _prefix<Prefix>(tail.previous);
  }
}

template <auto Tag, class Fn, class Input, auto Message, class OnFailure,
          class ContextRef, bool Terminal, bool LocalSuffix>
struct StageFrame<Tagged<Tag, Fn, Input, Message>, OnFailure, ContextRef, Terminal,
                  LocalSuffix>
{
  using Operation = Tagged<Tag, Fn, Input, Message>;
  using Return = typename Operation::Return;
  using Fault = typename Operation::template ScopedFault<ContextRef>;
  using Returned = typename CompletionOf<Return>::Value;
  static constexpr std::size_t COUNT = 1;
  static constexpr bool ASYNC = Operation::ASYNC;
  static constexpr bool AWAITS_FAILURE =
      CompletionOf<std::invoke_result_t<OnFailure&, Fault&>>::ASYNC;

  // synchronous terminal consumption can use a small local result
  // retain larger results in the coroutine frame to bound additional stack usage
  static constexpr std::size_t INLINE_RESULT_LIMIT = 2048;
  static constexpr bool RETAIN =
      (!std::is_void_v<typename Operation::Payload> &&
       (!Terminal || sizeof(Returned) > INLINE_RESULT_LIMIT)) ||
      AWAITS_FAILURE;

  struct NoValue
  {
  };

  [[no_unique_address]] std::conditional_t<RETAIN, Held<Returned>, NoValue>
      returned;

  typename Operation::Value& value()
  {
    if constexpr (std::is_void_v<typename Operation::Payload>) {
      return UNIT;
    }
    else {
      return _payload<typename Operation::Payload>(returned.get());
    }
  }

  template <std::size_t I>
  auto locate(const StageCall<Operation, Input, ContextRef>& call)
  {
    static_assert(I == 0);
    return LocatedStage{.frame = *this, .call = call};
  }

  template <class Failure>
  bool finish(Returned& outcome, FaultRoute<Failure, ContextRef> route)
  {
    if (outcome) {
      if constexpr (Terminal) {
        route.failure.complete_value(
            _payload<typename Operation::Payload>(outcome));
      }
      return true;
    }
    if constexpr (AWAITS_FAILURE) {
      route.failure.retain(
          FaultValue<Operation, Returned, ContextRef>{.returned = outcome,
                                                      .context = route.context});
    }
    else {
      route.failure.template complete_failure<Operation>(outcome, route.context);
    }
    return false;
  }

  template <class Failure>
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

template <class Fn, class Input, class OnFailure, class ContextRef, bool Terminal,
          bool LocalSuffix>
struct StageFrame<Nested<Fn, Input>, OnFailure, ContextRef, Terminal, LocalSuffix>
{
  using Operation = Nested<Fn, Input>;
  using Child = typename Operation::Child;
  using Tail = typename Child::LastStage;
  using ChildContext = ContextScope<typename Child::ContextType, ContextRef>;
  using Suffix =
      std::conditional_t<LocalSuffix, SyncSuffix<Tail, OnFailure, ChildContext>,
                         NoSuffix<Tail>>;
  using Prefix = typename Suffix::Prefix;
  using Stages =
      ChainFrame<Prefix, OnFailure, ChildContext, Terminal, LocalSuffix>;
  static constexpr std::size_t COUNT = 1 + Stages::COUNT;
  static constexpr bool ASYNC = false;
  static constexpr bool AWAITS_FAILURE = Stages::AWAITS_FAILURE;

  Held<Child> child;
  // later stages can borrow from both the child chain and its context
  [[no_unique_address]] Stages stages;

  typename Child::Value& value()
  {
    return stages.value();
  }

  template <std::size_t I>
  auto locate(const StageCall<Operation, Input, ContextRef>& call)
  {
    if constexpr (I == 0) {
      return LocatedStage{.frame = *this, .call = call};
    }
    else {
      return stages.template locate<I - 1>(ChainScope{
          .tail = _prefix<Prefix>(child.get()._tail),
          .context = _extend_context(child.get()._frames, call.context)});
    }
  }

  template <class R, class Route>
  R resume_suffix(Route route)
    requires LocalSuffix
  {
    auto& chain = child.get();
    auto context = _extend_context(chain._frames, route.context);
    auto next = [&](auto& value) -> R {
      return SyncExecutor::resume<R, Prefix::COUNT>(
          chain._tail,
          SyncRoute{.on_value = route.on_value,
                    .on_failure = route.on_failure,
                    .context = context},
          value);
    };
    return stages.template resume_suffix<R>(
        SyncRoute{.on_value = next,
                  .on_failure = route.on_failure,
                  .context = context});
  }

  template <class Failure>
  bool run(const StageCall<Operation, Input, ContextRef>& call,
           [[maybe_unused]] Failure& failure)
  {
    child.construct([&] { return call.invoke(); });
    return true;
  }
};

template <class OnFailure, class ContextRef, bool Terminal, bool LocalSuffix>
struct ChainFrame<Start, OnFailure, ContextRef, Terminal, LocalSuffix>
{
  static constexpr std::size_t COUNT = 0;
  static constexpr bool AWAITS_FAILURE = false;

  ValueSlot<void>& value()
  {
    return UNIT;
  }
};

template <class Previous, class Operation, class OnFailure, class ContextRef,
          bool Terminal, bool LocalSuffix>
struct ChainFrame<Stage<Previous, Operation>, OnFailure, ContextRef, Terminal,
                  LocalSuffix>
{
  using Earlier = ChainFrame<Previous, OnFailure, ContextRef>;
  using Current =
      StageFrame<Operation, OnFailure, ContextRef, Terminal, LocalSuffix>;
  static constexpr std::size_t COUNT = Earlier::COUNT + Current::COUNT;

  [[no_unique_address]] Earlier previous;
  static constexpr bool AWAITS_FAILURE =
      Earlier::AWAITS_FAILURE || Current::AWAITS_FAILURE;

  [[no_unique_address]] Current current;

  typename Operation::Value& value()
  {
    return current.value();
  }

  template <class R, class Route>
  R resume_suffix(Route route)
    requires LocalSuffix
  {
    if constexpr (requires { typename Operation::Child; }) {
      return current.template resume_suffix<R>(route);
    }
    else {
      return route.on_value(value());
    }
  }

  template <std::size_t I>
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

// Synchronous stages after the final suspension can use local storage.
template <class Tail, class OnFailure, class ContextRef>
struct SyncSuffix : NoSuffix<Tail>
{
};

template <class Previous, class Operation, class OnFailure, class ContextRef>
  requires(!Operation::ASYNC)
struct SyncSuffix<Stage<Previous, Operation>, OnFailure, ContextRef>
{
  using Earlier = SyncSuffix<Previous, OnFailure, ContextRef>;
  using Prefix = typename Earlier::Prefix;
  static constexpr std::size_t BYTES =
      Earlier::BYTES + sizeof(StageFrame<Operation, OnFailure, ContextRef>);
};

template <class Previous, class Fn, class Input, class OnFailure, class ContextRef>
  requires Nested<Fn, Input>::ASYNC
struct SyncSuffix<Stage<Previous, Nested<Fn, Input>>, OnFailure, ContextRef>
{
  using Prefix = Stage<Previous, Nested<Fn, Input>>;
  using Frame = StageFrame<Nested<Fn, Input>, OnFailure, ContextRef>;
  using Child =
      SyncSuffix<typename Frame::Tail, OnFailure, typename Frame::ChildContext>;
  static constexpr std::size_t BYTES = Child::BYTES;
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_FRAMES_HPP
