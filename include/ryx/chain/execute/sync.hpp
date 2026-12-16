#ifndef RYX_CHAIN_EXECUTE_SYNC_HPP
#define RYX_CHAIN_EXECUTE_SYNC_HPP

#include "ryx/attributes.hpp"
#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"

#include <cstddef>
#include <functional>
#include <type_traits>

namespace ryx::detail {

template <class OnValue, class OnFailure, class ContextRef = NoContext>
struct SyncRoute
{
  OnValue& on_value;
  OnFailure& on_failure;
  RYX_NO_UNIQUE_ADDRESS ContextRef context{};
};

struct SyncExecutor
{
  template <class R, class Chain, class Route>
  static R run(Chain& chain, Route route)
  {
    if constexpr (Chain::HAS_CONTEXT) {
      auto context = _extend_context(chain._frames, route.context);
      SyncRoute scoped{.on_value = route.on_value,
                       .on_failure = route.on_failure,
                       .context = context};
      return _walk<R, 0>(Cursor{.tail = chain._tail, .route = scoped}, UNIT);
    }
    else {
      return _walk<R, 0>(Cursor{.tail = chain._tail, .route = route}, UNIT);
    }
  }

  template <class R, std::size_t I, class Tail, class Route, class Input>
  static R resume(Tail& tail, Route route, Input& input)
  {
    return _walk<R, I>(Cursor{.tail = tail, .route = route}, input);
  }

private:
  template <class Tail, class Route> struct Cursor
  {
    Tail& tail;
    Route& route;
  };

  template <class R, std::size_t I, class Tail, class Route, class Input>
  static R _walk(Cursor<Tail, Route> cursor, Input& input)
  {
    if constexpr (I == Tail::COUNT) {
      return cursor.route.on_value(input);
    }
    else {
      return _step<R, I>(cursor, input);
    }
  }

  template <class R, std::size_t I, class Tail, class Route, class Input>
  static R _step(Cursor<Tail, Route> cursor, Input& input)
  {
    auto& operation = cursor.tail.template operation_at<I>();
    using Operation = std::remove_reference_t<decltype(operation)>;

    if constexpr (std::is_same_v<Input, const Unit>) {
      return _advance<R, I, Operation>(cursor, operation.fn());
    }
    else if constexpr (std::is_member_pointer_v<decltype(operation.fn)>) {
      return _advance<R, I, Operation>(cursor, std::invoke(operation.fn, input));
    }
    else {
      return _advance<R, I, Operation>(cursor, operation.fn(input));
    }
  }

  template <class R, std::size_t I, class Operation, class Tail, class Route,
            class Returned>
  static R _advance(Cursor<Tail, Route> cursor, Returned&& returned)
  {
    if constexpr (requires { typename Operation::Child; }) {
      return _enter_child<R, I>(cursor, returned);
    }
    else {
      if (!returned) {
        return _fail<R, Operation>(cursor.route, returned);
      }
      return _walk<R, I + 1>(cursor,
                             _payload<typename Operation::Payload>(returned));
    }
  }

  template <class R, std::size_t I, class Tail, class Route, class Child>
  static R _enter_child(Cursor<Tail, Route> cursor, Child& child)
  {
    if constexpr (I + 1 == Tail::COUNT) {
      return run<R>(child, cursor.route);
    }
    else {
      auto next = [&](auto& value) -> R {
        return _walk<R, I + 1>(cursor, value);
      };
      return run<R>(child, SyncRoute{.on_value = next,
                                     .on_failure = cursor.route.on_failure,
                                     .context = cursor.route.context});
    }
  }

  template <class R, class Operation, class Route, class Returned>
  static R _fail(Route& route, Returned& returned)
  {
    if constexpr (requires {
                    route.on_failure.template from<Operation>(returned,
                                                              route.context);
                  })
    {
      return route.on_failure.template from<Operation>(returned, route.context);
    }
    else {
      auto failure = Operation::failure(returned, route.context);
      return route.on_failure(failure);
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_SYNC_HPP
