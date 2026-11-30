#ifndef RYX_CHAIN_CHAIN_HPP
#define RYX_CHAIN_CHAIN_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/execute/async.hpp"
#include "ryx/chain/execute/frames.hpp"
#include "ryx/chain/execute/held.hpp"
#include "ryx/chain/execute/sync.hpp"
#include "ryx/chain/match.hpp"
#include "ryx/chain/stage.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <expected>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ryx::detail {

template <class Tail, bool HasContext = false> class Chain
{
public:
  using Value = typename Tail::Value;
  using Failures = typename Tail::Failures;
  static constexpr bool ASYNC = Tail::ASYNC;
  using Payload =
      std::conditional_t<std::is_same_v<Value, ValueSlot<void>>, void, Value>;
  using Outcome = typename Failures::template Outcome<Payload>;

private:
  template <class> friend struct AsyncExecutor;
  template <class, class> friend struct StageFrame;
  friend struct SyncExecutor;
  using LastStage = Tail;
  static constexpr bool HAS_CONTEXT = HasContext;
  using Frames = std::conditional_t<HasContext, std::vector<std::string>, Empty>;

  [[no_unique_address]] Tail _tail;
  [[no_unique_address]] Frames _frames;

public:
  explicit Chain(Tail tail, Frames frames = {})
      : _tail(std::move(tail))
      , _frames(std::move(frames))
  {
  }

  template <FixedString Tag, class Fn> [[nodiscard]] auto next(Fn&& fn) &&
  {
    return _append<Tagged<Tag, std::decay_t<Fn>, Value>>(std::forward<Fn>(fn));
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
      return Chain<Next, HasContext>(
          Next{.previous = std::move(_tail.previous),
               .operation = {std::move(_tail.operation.fn)}},
          std::move(_frames));
    }
  }

  [[nodiscard]] auto ctx(std::string_view text) &&
  {
    if constexpr (HasContext) {
      _frames.emplace_back(text);
      return std::move(*this);
    }
    else {
      std::vector<std::string> frames;
      frames.emplace_back(text);
      return Chain<Tail, true>(std::move(_tail), std::move(frames));
    }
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
  auto match(OnValue on_value, Arms... arms) &&
  {
    constexpr bool COVERED = Failures::template COVERS<Arms...>;
    static_assert(COVERED, "ryx match requires exactly one on arm per tag");
    if constexpr (COVERED) {
      using OnFailure = MatchArms<Arms...>;
      using Output =
          decltype(_match_return<Value, OnValue, OnFailure>(Failures{}));

      auto call_on_value =
          [fn = std::move(on_value)](Value& value) mutable -> decltype(auto) {
        return _invoke(fn, value);
      };
      return _finish<typename Output::Value, Output::ASYNC>(
          Terminal{.on_value = std::move(call_on_value),
                   .on_failure = OnFailure{std::move(arms)...}});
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

    auto on_failure = []<class Fault>(Fault& failure) -> Outcome {
      return Outcome(std::unexpect, std::move(failure));
    };
    return _finish<Outcome>(
        Terminal{.on_value = on_value, .on_failure = on_failure});
  }

  template <class Operation, class Fn> auto _append(Fn&& fn)
  {
    using Next = Stage<Tail, Operation>;
    return Chain<Next, HasContext>(
        Next{.previous = std::move(_tail), .operation = {std::forward<Fn>(fn)}},
        std::move(_frames));
  }

  template <class R, bool AsyncArms = false, class OnValue, class OnFailure>
  auto _finish(Terminal<OnValue, OnFailure> terminal)
  {
    if constexpr (ASYNC || AsyncArms) {
      using Indices = std::make_index_sequence<ChainFrame<Tail, OnFailure>::COUNT>;
      return AsyncExecutor<Indices>::template run<R, AsyncArms>(
          std::move(*this), std::move(terminal));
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
