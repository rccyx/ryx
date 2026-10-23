#ifndef RYX_DETAIL_DISPATCH_HPP
#define RYX_DETAIL_DISPATCH_HPP

#include "ryx/failure.hpp"
#include "ryx/result.hpp"

#include <cstddef>
#include <functional>
#include <string_view>
#include <type_traits>
#include <variant>

namespace ryx::detail {

struct Unit
{
};

inline constexpr Unit UNIT{};

template <class T>
using Slot = std::conditional_t<std::is_void_v<T>, const Unit, T>;

template <class Fn, class Value> decltype(auto) _invoke(Fn& fn, Value& value)
{
  if constexpr (std::is_same_v<Value, const Unit>) {
    static_assert(std::is_invocable_v<Fn&>,
                  "ryx callback after void takes no arguments");
    return std::invoke(fn);
  }
  else {
    static_assert(std::is_invocable_v<Fn&, Value&>,
                  "ryx callback must accept the previous value");
    return std::invoke(fn, value);
  }
}

template <class T, class Outcome> Slot<T>& _value(Outcome& outcome)
{
  if constexpr (std::is_void_v<T>) {
    return UNIT;
  }
  else {
    return *outcome;
  }
}

template <class Entry, class... Entries>
inline constexpr std::size_t TAG_COUNT =
    (std::size_t{0} + ... + (Entry::tag() == Entries::tag() ? 1U : 0U));

template <class... Entries> struct Tags
{
  template <class T> using Outcome = Result<T, std::variant<Entries...>>;

  template <class... Arms>
  static constexpr bool COVERS = sizeof...(Entries) == sizeof...(Arms) &&
                                 ((TAG_COUNT<Entries, Arms...> == 1) && ...);

  template <class... Incoming>
  static auto append([[maybe_unused]] Tags<Incoming...> incoming)
  {
    // both tag lists were checked as their chains were built
    static_assert(((TAG_COUNT<Incoming, Entries...> == 0) && ...),
                  "ryx requires unique tags across the chain");
    return Tags<Entries..., Incoming...>{};
  }
};

template <FixedString Tag, class Fn> struct Arm
{
  [[no_unique_address]] Fn fn;

  static constexpr std::string_view tag() noexcept
  {
    return Tag.view();
  }

  template <class E> decltype(auto) operator()(Failure<Tag, E>& failure)
  {
    static_assert(std::is_invocable_v<Fn&, Failure<Tag, E>&>,
                  "ryx error handler must accept its tagged failure type");
    return std::invoke(fn, failure);
  }
};

template <class... Arms> struct Dispatch : Arms...
{
  using Arms::operator()...;
};

template <class... Arms> Dispatch(Arms...) -> Dispatch<Arms...>;

template <class Success, class Error> struct Terminal
{
  Success success;
  Error error;
};

template <class Success, class Error, bool AsyncTerminal = false> struct Route
{
  Success success;
  Error& error;
};

} // namespace ryx::detail

#endif // RYX_DETAIL_DISPATCH_HPP
