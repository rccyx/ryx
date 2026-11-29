#ifndef RYX_DETAIL_CHAIN_HPP
#define RYX_DETAIL_CHAIN_HPP

#include "ryx/detail/async.hpp"
#include "ryx/detail/context.hpp"
#include "ryx/detail/dispatch.hpp"
#include "ryx/detail/execute.hpp"
#include "ryx/detail/slot.hpp"
#include "ryx/detail/stage.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"
#include "ryx/task.hpp"

#include <concepts>
#include <expected>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ryx::detail {

template <class Success, class... Errors> struct MatchOutput
{
  using Value = typename CompletionOf<Success>::Value;
  static constexpr bool ASYNC =
      CompletionOf<Success>::ASYNC || (CompletionOf<Errors>::ASYNC || ...);
  static_assert((std::same_as<Value, typename CompletionOf<Errors>::Value> && ...),
                "ryx match arms must return the same type");
};

template <class Input, class Ok, class Dispatch, class... Faults>
auto _match_output(Tags<Faults...>)
    -> MatchOutput<decltype(_invoke(std::declval<Ok&>(), std::declval<Input&>())),
                   std::invoke_result_t<Dispatch&, Faults&>...>;

template <class Pipeline, bool HasContext = false> class Chain
{
public:
  using Value = typename Pipeline::Value;
  using Failures = typename Pipeline::Failures;
  static constexpr bool ASYNC = Pipeline::ASYNC;
  using Payload =
      std::conditional_t<std::is_same_v<Value, Slot<void>>, void, Value>;
  using Outcome = typename Failures::template Outcome<Payload>;

private:
  template <class> friend struct AsyncExecutor;
  template <class, class> friend struct AsyncStep;
  using Plan = Pipeline;
  static constexpr bool HAS_CONTEXT = HasContext;
  using Frames = std::conditional_t<HasContext, std::vector<std::string>, Empty>;

  [[no_unique_address]] Pipeline _pipeline;
  [[no_unique_address]] Frames _ctx;

public:
  explicit Chain(Pipeline pipeline, Frames frames = {})
      : _pipeline(std::move(pipeline))
      , _ctx(std::move(frames))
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
    using Op = decltype(_pipeline.operation);
    if constexpr (Op::NESTED) {
      static_assert(!Op::NESTED, "ryx msg requires a tagged stage");
    }
    else {
      static_assert(Op::Fault::msg().empty(), "ryx msg already set for stage");
      static_assert(!Message.view().empty(), "ryx msg must not be empty");
      using Next = Stage<decltype(_pipeline.previous),
                         typename Op::template Described<Message>>;
      return Chain<Next, HasContext>(
          Next{std::move(_pipeline.previous), {std::move(_pipeline.operation.fn)}},
          std::move(_ctx));
    }
  }

  [[nodiscard]] auto ctx(std::string_view text) &&
  {
    if constexpr (HasContext) {
      _ctx.emplace_back(text);
      return std::move(*this);
    }
    else {
      std::vector<std::string> frames;
      frames.emplace_back(text);
      return Chain<Pipeline, true>(std::move(_pipeline), std::move(frames));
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

  template <class Ok, class... Arms> auto match(Ok ok, Arms... arms) &&
  {
    constexpr bool COVERED = Failures::template COVERS<Arms...>;
    static_assert(COVERED, "ryx match requires exactly one on arm per tag");
    if constexpr (COVERED) {
      using Handlers = Dispatch<Arms...>;
      using Output = decltype(_match_output<Value, Ok, Handlers>(Failures{}));

      auto success = [fn = std::move(ok)](Value& value) mutable -> decltype(auto) {
        return _invoke(fn, value);
      };
      return _finish<typename Output::Value, Output::ASYNC>(
          Terminal{std::move(success), Handlers{std::move(arms)...}});
    }
  }

  template <class R, class Pass, class Error>
  R execute_sync(Route<Pass, Error> route)
  {
    if constexpr (HasContext) {
      const Context context{_ctx, route.context};
      route.context = &context;
      return _pipeline.template sync<R>(UNIT, route);
    }
    else {
      return _pipeline.template sync<R>(UNIT, route);
    }
  }

private:
  auto _into_outcome()
  {
    auto success = [](Value& value) -> Outcome {
      if constexpr (std::is_void_v<Payload>) {
        return ok();
      }
      else {
        return Outcome(std::in_place, std::move(value));
      }
    };

    auto error = []<class Fault>(Fault& failure) -> Outcome {
      return Outcome(std::unexpect, std::move(failure));
    };
    return _finish<Outcome>(Terminal{success, error});
  }

  template <class Operation, class Fn> auto _append(Fn&& fn)
  {
    using Next = Stage<Pipeline, Operation>;
    return Chain<Next, HasContext>(
        Next{std::move(_pipeline), Operation{std::forward<Fn>(fn)}},
        std::move(_ctx));
  }

  template <class R, bool AsyncHandlers = false, class Success, class Error>
  auto _finish(Terminal<Success, Error> terminal)
  {
    if constexpr (ASYNC || AsyncHandlers) {
      using Indices = std::make_index_sequence<Execution<Pipeline, Error>::COUNT>;
      return AsyncExecutor<Indices>::template run<R, AsyncHandlers>(
          std::move(*this), std::move(terminal));
    }
    else {
      return execute_sync<R>(Route{terminal.success, terminal.error});
    }
  }
};

} // namespace ryx::detail

#endif // RYX_DETAIL_CHAIN_HPP
