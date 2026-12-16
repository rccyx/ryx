#ifndef RYX_CHAIN_EXECUTE_ROUTE_HPP
#define RYX_CHAIN_EXECUTE_ROUTE_HPP

#include "ryx/attributes.hpp"
#include "ryx/chain/callback.hpp"
#include "ryx/chain/match.hpp"
#include "ryx/chain/tags.hpp"
#include "ryx/held.hpp"
#include "ryx/task.hpp"

#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace ryx::detail {

struct NoFaults
{
};

template <class Tuple> struct FaultStorage;

template <class... Faults> struct FaultStorage<std::tuple<Faults...>>
{
  using Type = std::variant<std::monostate, Faults...>;
};

template <class Fault> struct FaultStorage<std::tuple<Fault>>
{
  using Type = Held<Fault>;
};

template <class OnFailure, class Entries> struct AsyncFaults;

template <class OnFailure, class... Faults>
struct AsyncFaults<OnFailure, Tags<Faults...>>
{
private:
  template <class Fault>
  static constexpr bool ASYNC =
      CompletionOf<std::invoke_result_t<OnFailure&, Fault&>>::ASYNC;

  static auto _storage()
  {
    if constexpr (!(ASYNC<Faults> || ...)) {
      return std::type_identity<NoFaults>{};
    }
    else {
      using Selected = decltype(std::tuple_cat(
          std::declval<std::conditional_t<ASYNC<Faults>, std::tuple<Faults>,
                                          std::tuple<>>>()...));
      return std::type_identity<typename FaultStorage<Selected>::Type>{};
    }
  }

public:
  using Type = typename decltype(_storage())::type;
};

template <class R, class ValueFn, class FailureFn>
struct AsyncTerminal : OutputLink<R>
{
  using Output = R;
  using OnFailure = FailureFn;

  RYX_NO_UNIQUE_ADDRESS ValueFn on_value;
  RYX_NO_UNIQUE_ADDRESS FailureFn on_failure;

  explicit AsyncTerminal(Terminal<ValueFn, FailureFn>&& terminal)
      : on_value(std::move(terminal.on_value))
      , on_failure(std::move(terminal.on_failure))
  {
  }

  template <class Fn> auto complete(Fn&& fn)
  {
    if constexpr (std::is_void_v<R>) {
      return std::forward<Fn>(fn)();
    }
    else {
      return this->output->store(std::forward<Fn>(fn));
    }
  }
};

template <class Terminal, class Faults> struct AsyncFailure
{
  using R = typename Terminal::Output;
  using Awaiter = decltype(std::declval<task<R>>().operator co_await());

  static constexpr bool AWAITS_FAILURE = !std::is_same_v<Faults, NoFaults>;
  Terminal& terminal;
  RYX_NO_UNIQUE_ADDRESS Faults faults;
  RYX_NO_UNIQUE_ADDRESS std::conditional_t<AWAITS_FAILURE, Awaiter, Empty> pending;

  template <class Value> void complete_value(Value& value)
  {
    terminal.complete(
        [&]() -> decltype(auto) { return terminal.on_value(value); });
  }

  template <class Value> void retain(Value value)
  {
    using Fault = typename Value::Fault;
    if constexpr (std::is_same_v<Faults, Held<Fault>>) {
      faults.construct([&] { return static_cast<Fault>(std::move(value)); });
      pending = terminal.on_failure(faults.get()).operator co_await();
    }
    else {
      auto& fault = faults.template emplace<Fault>(std::move(value));
      pending = terminal.on_failure(fault).operator co_await();
    }
  }

  template <class Operation, class Returned, class Scope>
  void complete_failure(Returned& returned, Scope context)
  {
    if constexpr (requires {
                    terminal.on_failure.template from<Operation>(returned,
                                                                 context);
                  })
    {
      terminal.complete([&] {
        return terminal.on_failure.template from<Operation>(returned, context);
      });
    }
    else {
      auto fault = Operation::failure(returned, context);
      terminal.complete(
          [&]() -> decltype(auto) { return terminal.on_failure(fault); });
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_ROUTE_HPP
