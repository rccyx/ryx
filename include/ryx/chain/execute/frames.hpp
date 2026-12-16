#ifndef RYX_CHAIN_EXECUTE_FRAMES_HPP
#define RYX_CHAIN_EXECUTE_FRAMES_HPP

#include "ryx/attributes.hpp"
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
  RYX_NO_UNIQUE_ADDRESS ContextRef context;
};

template <class Operation, class Input, class ContextRef> struct StageCall
{
  Operation& operation;
  Input& input;
  RYX_NO_UNIQUE_ADDRESS ContextRef context;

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
  RYX_NO_UNIQUE_ADDRESS ContextRef context;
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

template <class Tail, class OnFailure, class ContextRef>
struct SyncSuffix;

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

  RYX_NO_UNIQUE_ADDRESS std::conditional_t<RETAIN, Held<Returned>, NoValue>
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

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_FRAMES_HPP
