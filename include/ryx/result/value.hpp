#ifndef RYX_RESULT_VALUE_HPP
#define RYX_RESULT_VALUE_HPP

#if !defined(__cpp_exceptions) && !defined(_CPPUNWIND)
#  include <cstdlib>
#endif

#include <expected>
#include <functional>
#include <type_traits>
#include <utility>

namespace ryx {

template <class T, class E> class Result;

namespace detail {

struct FromInvoke
{
};

template <class T> inline constexpr bool IS_RESULT = false;
template <class T, class E>
inline constexpr bool IS_RESULT<std::expected<T, E>> = true;
template <class T, class E> inline constexpr bool IS_RESULT<Result<T, E>> = true;

template <class T> struct OkValue
{
  T payload;

  template <class... Args>
  constexpr OkValue([[maybe_unused]] std::in_place_t place, Args&&... args)
      : payload(std::forward<Args>(args)...)
  {
  }

  template <class Fn, class... Args>
  constexpr OkValue([[maybe_unused]] FromInvoke place, Fn&& fn, Args&&... args)
      : payload(std::invoke(std::forward<Fn>(fn), std::forward<Args>(args)...))
  {
  }
};

template <> struct OkValue<void>
{
};

template <class E> [[noreturn]] void _bad_value_access([[maybe_unused]] E&& cause)
{
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
  using Error = std::remove_cvref_t<E>;
  if constexpr (std::is_lvalue_reference_v<E>) {
    throw std::bad_expected_access<Error>(std::as_const(cause));
  }
  else {
    throw std::bad_expected_access<Error>(std::forward<E>(cause));
  }
#else
  std::abort();
#endif
}

template <class Self, class G> constexpr auto _error_or(Self&& self, G&& fallback)
{
  using E = typename std::remove_cvref_t<Self>::error_type;
  using Source =
      std::conditional_t<std::is_lvalue_reference_v<Self> ||
                             std::is_const_v<std::remove_reference_t<Self>>,
                         const E&, E&&>;
  static_assert(std::is_constructible_v<E, Source>);
  static_assert(std::is_convertible_v<G, E>);
  return self ? static_cast<E>(std::forward<G>(fallback))
              : E(static_cast<Source>(self.error()));
}

template <class Target, class Source>
constexpr decltype(auto) _copy_input(const Source& source)
{
  if constexpr (std::is_same_v<Target, Source>) {
    return source;
  }
  else {
    return Source(source);
  }
}

} // namespace detail

template <class T>
[[nodiscard]] constexpr auto ok(T&& value) -> detail::OkValue<std::decay_t<T>>
{
  return {std::in_place, std::forward<T>(value)};
}

[[nodiscard]] constexpr auto ok() -> detail::OkValue<void>
{
  return {};
}

template <class E> [[nodiscard]] constexpr auto err(E&& cause)
{
  return std::unexpected<std::decay_t<E>>(std::forward<E>(cause));
}

} // namespace ryx

#endif // RYX_RESULT_VALUE_HPP
