#ifndef RYX_CHAIN_CHAIN_HPP
#define RYX_CHAIN_CHAIN_HPP

#include "ryx/attributes.hpp"
#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"
#include "ryx/chain/execute/async.hpp"
#include "ryx/chain/execute/sync.hpp"
#include "ryx/chain/match.hpp"
#include "ryx/chain/stage.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <expected>
#include <tuple>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <class Outcome> struct OutcomeFailure
{
  template <class Fault> Outcome operator()(Fault& failure) const
  {
    return Outcome(std::unexpect, std::move(failure));
  }

  template <class Operation, class Returned, class Scope>
    requires(!std::is_trivially_move_constructible_v<
             typename Operation::template ScopedFault<Scope>>)
  Outcome from(Returned& returned, Scope context) const
  {
    using Value = FaultValue<Operation, Returned, Scope>;
    return Outcome(std::unexpect, std::in_place_type<typename Value::Fault>,
                   Value{.returned = returned, .context = context});
  }
};

template <class Tail, class Frames = std::tuple<>> class Chain
{
public:
  using Value = typename Tail::Value;
  using Failures =
      typename Tail::Failures::template WithContext<ContextValues<Frames>>;
  static constexpr bool ASYNC = Tail::ASYNC;
  using Payload =
      std::conditional_t<std::is_same_v<Value, ValueSlot<void>>, void, Value>;
  using Outcome = typename Failures::template Outcome<Payload>;

private:
  friend struct AsyncExecutor;
  template <class, class, class, bool, bool> friend struct StageFrame;
  friend struct SyncExecutor;
  using LastStage = Tail;
  static constexpr bool HAS_CONTEXT = std::tuple_size_v<Frames> != 0;
  using ContextType = Frames;
  using RootContext = ContextScope<Frames>;

  RYX_NO_UNIQUE_ADDRESS Tail _tail;
  RYX_NO_UNIQUE_ADDRESS Frames _frames;

public:
  template <class Previous, class Fn>
  static Chain build(Previous&& previous, Fn&& fn, Frames&& frames = {})
  {
    // GCC scalar-replaces the temporary aggregate more effectively for
    // trivial captures
    // observable moves still need direct construction
    if constexpr (std::is_trivially_move_constructible_v<Tail>) {
      return Chain(Tail{.previous = std::forward<Previous>(previous),
                        .operation = {std::forward<Fn>(fn)}},
                   std::move(frames));
    }
    else {
      return Chain(std::in_place, std::forward<Previous>(previous),
                   std::forward<Fn>(fn), std::move(frames));
    }
  }

  explicit Chain(Tail&& tail, Frames&& frames = {})
      : _tail(std::move(tail))
      , _frames(std::move(frames))
  {
  }

  template <class Previous, class Fn>
  explicit Chain([[maybe_unused]] std::in_place_t place, Previous&& previous,
                 Fn&& fn, Frames&& frames = {})
      : _tail{.previous = std::forward<Previous>(previous),
              .operation = {std::forward<Fn>(fn)}}
      , _frames(std::move(frames))
  {
  }

  template <class... Args>
  explicit Chain(Tail&& tail, [[maybe_unused]] std::in_place_t place,
                 Args&&... args)
      : _tail(std::move(tail))
      , _frames(std::forward<Args>(args)...)
  {
  }

  template <FixedString Tag, class Fn> [[nodiscard]] auto next(Fn&& fn) &&
  {
    return _append<Tagged<Tag, std::decay_t<Fn>, Value>>(std::forward<Fn>(fn));
  }

  template <FixedString Tag, auto Fn> [[nodiscard]] auto next() &&
  {
    return std::move(*this).template next<Tag>(StaticCall<Fn>{});
  }

  template <class Fn> [[nodiscard]] auto next(Fn&& fn) &&
  {
    return _append<Nested<std::decay_t<Fn>, Value>>(std::forward<Fn>(fn));
  }

  template <FixedString Message> [[nodiscard]] auto msg() &&
  {
    using Op = decltype(_tail.operation);
    constexpr bool TAGGED = requires { typename Op::Fault; };
    if constexpr (!TAGGED) {
      static_assert(TAGGED, "ryx msg requires a tagged stage");
    }
    else {
      static_assert(Op::Fault::msg().empty(), "ryx msg already set for stage");
      static_assert(!Message.view().empty(), "ryx msg must not be empty");
      using Next = Stage<decltype(_tail.previous),
                         typename Op::template WithMessage<Message>>;
      return Chain<Next, Frames>::build(std::move(_tail.previous),
                                        std::move(_tail.operation.fn),
                                        std::move(_frames));
    }
  }

  template <class T> [[nodiscard]] auto ctx(T&& value) &&
  {
    using Next = JoinedContext<Frames, std::tuple<ContextStorage<T>>>;
    return std::apply(
        [&](auto&&... previous) {
          return Chain<Tail, Next>(std::move(_tail), std::in_place,
                                   std::forward<decltype(previous)>(previous)...,
                                   std::forward<T>(value));
        },
        std::move(_frames));
  }

  template <FixedString Text> [[nodiscard]] auto ctx() &&
  {
    return std::move(*this).ctx(StaticText<Text>{});
  }

  [[nodiscard]] operator Outcome() &&
    requires(!ASYNC)
  {
    return _into_outcome();
  }

  [[nodiscard]] operator task<Outcome>() &&
    requires ASYNC
  {
    return _into_outcome();
  }

  [[nodiscard]] auto operator co_await() &&
    requires ASYNC
  {
    return _into_outcome().operator co_await();
  }

  template <class OnValue, class... Arms>
  auto match(OnValue&& on_value, Arms&&... arms) &&
  {
    constexpr bool COVERED = Failures::template COVERS<std::decay_t<Arms>...>;
    static_assert(COVERED, "ryx match requires exactly one on arm per tag");
    if constexpr (COVERED) {
      using OnFailure = MatchArms<std::decay_t<Arms>...>;
      using Handlers = Terminal<ValueArm<std::decay_t<OnValue>, Value>, OnFailure>;
      using Output =
          decltype(_match_return<Value, std::decay_t<OnValue>, OnFailure>(
              Failures{}));
      return _finish<typename Output::Value, Output::ASYNC>(
          Handlers{.on_value = {std::forward<OnValue>(on_value)},
                   .on_failure = {std::forward<Arms>(arms)...}});
    }
  }

private:
  auto _into_outcome()
  {
    auto on_value = [](Value& value) -> Outcome {
      if constexpr (std::is_void_v<Payload>) {
        return ok();
      }
      else {
        return Outcome(std::in_place, std::move(value));
      }
    };

    const OutcomeFailure<Outcome> on_failure;
    return _finish<Outcome>(
        Terminal{.on_value = on_value, .on_failure = on_failure});
  }

  template <class Operation, class Fn> auto _append(Fn&& fn)
  {
    using Next = Stage<Tail, Operation>;
    return Chain<Next, Frames>::build(std::move(_tail), std::forward<Fn>(fn),
                                      std::move(_frames));
  }

  template <class R, bool AsyncArms = false, class OnValue, class OnFailure>
  auto _finish(Terminal<OnValue, OnFailure>&& terminal)
  {
    if constexpr (ASYNC || AsyncArms) {
      return AsyncExecutor::run<R>(std::move(*this), std::move(terminal));
    }
    else {
      return SyncExecutor::run<R>(*this,
                                  SyncRoute{.on_value = terminal.on_value,
                                            .on_failure = terminal.on_failure});
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_CHAIN_HPP
