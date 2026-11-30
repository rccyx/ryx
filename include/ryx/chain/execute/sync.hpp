#ifndef RYX_CHAIN_EXECUTE_SYNC_HPP
#define RYX_CHAIN_EXECUTE_SYNC_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/context.hpp"

#include <cstddef>
#include <type_traits>

namespace ryx::detail {

template <class OnValue, class OnFailure> struct SyncRoute
{
  OnValue& on_value;
  OnFailure& on_failure;
  const Context* context = nullptr;
};

struct SyncExecutor
{
  template <class R, class Chain, class Route>
  static R run(Chain& chain, Route route)
  {
    if constexpr (Chain::HAS_CONTEXT) {
      const Context context{.frames = chain._frames, .parent = route.context};
      route.context = &context;
      return _walk<R, 0>(Cursor{.tail = chain._tail, .route = route}, UNIT);
    }
    else {
      return _walk<R, 0>(Cursor{.tail = chain._tail, .route = route}, UNIT);
    }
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

    if constexpr (requires { typename Operation::Child; }) {
      auto child = _invoke(operation.fn, input);
      auto next = [&](auto& value) -> R {
        return _walk<R, I + 1>(cursor, value);
      };
      return run<R>(child, SyncRoute{.on_value = next,
                                     .on_failure = cursor.route.on_failure,
                                     .context = cursor.route.context});
    }
    else {
      auto returned = _invoke(operation.fn, input);
      if (!returned) {
        auto failure = Operation::failure(returned, cursor.route.context);
        return cursor.route.on_failure(failure);
      }
      return _walk<R, I + 1>(cursor,
                             _payload<typename Operation::Payload>(returned));
    }
  }
};

} // namespace ryx::detail

#endif // RYX_CHAIN_EXECUTE_SYNC_HPP
