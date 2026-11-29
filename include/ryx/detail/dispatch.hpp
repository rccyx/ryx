#ifndef RYX_DETAIL_DISPATCH_HPP
#define RYX_DETAIL_DISPATCH_HPP

#include "ryx/failure.hpp"
#include "ryx/result.hpp"

#include <cstddef>
#include <functional>
#include <string_view>
#include <type_traits>
#include <utility>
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

template <FixedString Tag> struct TagKey
{
};

template <std::size_t I, class Entry> struct IndexedKey : TagKey<Entry::TAG>
{
};

template <class Indices, class... Entries> struct TagSet;

template <std::size_t... I, class... Entries>
struct TagSet<std::index_sequence<I...>, Entries...> : IndexedKey<I, Entries>...
{
};

template <class... Entries> struct Tags
{
  template <class T> using Outcome = Result<T, std::variant<Entries...>>;

  using Keys = TagSet<std::index_sequence_for<Entries...>, Entries...>;

  template <class... Arms>
  static constexpr bool COVERS =
      sizeof...(Entries) == sizeof...(Arms) &&
      (std::is_convertible_v<TagSet<std::index_sequence_for<Arms...>, Arms...>*,
                             TagKey<Entries::TAG>*> &&
       ...);

  template <class... Incoming>
  static auto append([[maybe_unused]] Tags<Incoming...> incoming)
  {
    static_assert((!std::is_base_of_v<TagKey<Incoming::TAG>, Keys> && ...),
                  "ryx requires unique tags across the chain");
    return Tags<Entries..., Incoming...>{};
  }
};

template <FixedString Tag, class Fn> struct Arm
{
  static constexpr auto TAG = Tag;

  [[no_unique_address]] Fn fn;

  static constexpr std::string_view tag() noexcept
  {
    return Tag.view();
  }

  template <class E, FixedString Message>
  decltype(auto) operator()(Failure<Tag, E, Message>& failure)
  {
    static_assert(std::is_invocable_v<Fn&, Failure<Tag, E, Message>&>,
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

struct Context;

template <class Success, class Error> struct Route
{
  Success& success;
  Error& error;
  const Context* context = nullptr;
};

} // namespace ryx::detail

#endif // RYX_DETAIL_DISPATCH_HPP
