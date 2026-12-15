#ifndef RYX_CHAIN_CALLBACK_HPP
#define RYX_CHAIN_CALLBACK_HPP

#include "ryx/task.hpp"

#include <functional>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <auto Fn> struct StaticCall
{
  template <class... Args>
    requires std::is_invocable_v<decltype((Fn)), Args...>
  constexpr decltype(auto) operator()(Args&&... args) const
      noexcept(std::is_nothrow_invocable_v<decltype((Fn)), Args...>)
  {
    return std::invoke(Fn, std::forward<Args>(args)...);
  }
};

struct Unit
{
};

inline constexpr Unit UNIT{};

template <class T>
using ValueSlot = std::conditional_t<std::is_void_v<T>, const Unit, T>;

template <class Fn, class Value> decltype(auto) _invoke(Fn& fn, Value& value)
{
  if constexpr (std::is_same_v<Value, const Unit>) {
    static_assert(std::is_invocable_v<Fn&>,
                  "ryx callback after void takes no arguments");
    return fn();
  }
  else {
    static_assert(std::is_invocable_v<Fn&, Value&>,
                  "ryx callback must accept the previous value");
    if constexpr (std::is_member_pointer_v<Fn>) {
      return std::invoke(fn, value);
    }
    else {
      return fn(value);
    }
  }
}

template <class T, class Returned> ValueSlot<T>& _payload(Returned& returned)
{
  if constexpr (std::is_void_v<T>) {
    return UNIT;
  }
  else {
    return *returned;
  }
}

template <class T> struct Completion
{
  using Value = T;
  static constexpr bool ASYNC = false;
};

template <class T> struct Completion<task<T>>
{
  using Value = T;
  static constexpr bool ASYNC = true;
};

template <class T> using CompletionOf = Completion<std::remove_cvref_t<T>>;

} // namespace ryx::detail

#endif // RYX_CHAIN_CALLBACK_HPP
