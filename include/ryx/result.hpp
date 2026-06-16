#ifndef RYX_RESULT_HPP
#define RYX_RESULT_HPP

#include <concepts>
#include <expected>
#include <type_traits>
#include <utility>

namespace ryx {

namespace detail {

template <class T> struct Ok
{
  T value;

  template <class U>
  constexpr Ok([[maybe_unused]] std::in_place_t place, U&& input)
      : value(std::forward<U>(input))
  {
  }
};

template <> struct Ok<void>
{
};

} // namespace detail

template <class T>
[[nodiscard]] constexpr auto ok(T&& value) -> detail::Ok<std::decay_t<T>>
{
  return {std::in_place, std::forward<T>(value)};
}

[[nodiscard]] constexpr auto ok() -> detail::Ok<void>
{
  return {};
}

template <class E> [[nodiscard]] constexpr auto err(E&& cause)
{
  return std::unexpected<std::decay_t<E>>(std::forward<E>(cause));
}

template <class T, class E> class [[nodiscard]] Result
{
  // keep permissive payloads such as std::any out of expected's conversion checks
  using Stored = std::conditional_t<std::is_void_v<T>, void, detail::Ok<T>>;
  std::expected<Stored, E> _outcome;

public:
  using value_type = T;
  using error_type = E;

  template <class U>
    requires std::constructible_from<T, U&&>
  constexpr explicit Result([[maybe_unused]] std::in_place_t place, U&& value)
      : _outcome(std::in_place, std::in_place, std::forward<U>(value))
  {
  }

  template <class G>
    requires std::constructible_from<E, G&&>
  constexpr explicit Result([[maybe_unused]] std::unexpect_t failure, G&& cause)
      : _outcome(std::unexpect, std::forward<G>(cause))
  {
  }

  template <class U>
    requires std::constructible_from<T, U&&>
  constexpr Result(detail::Ok<U> success)
      : Result(std::in_place, std::move(success.value))
  {
  }

  constexpr Result([[maybe_unused]] detail::Ok<void> success)
    requires std::is_void_v<T>
      : _outcome(std::in_place)
  {
  }

  template <class G>
    requires std::constructible_from<E, G&&>
  constexpr Result(std::unexpected<G> failure)
      : Result(std::unexpect, std::move(failure).error())
  {
  }

  [[nodiscard]] constexpr explicit operator bool() const noexcept
  {
    return _outcome.has_value();
  }

  template <class Self>
  [[nodiscard]] constexpr decltype(auto) operator*(this Self&& self) noexcept
    requires(!std::is_void_v<T>)
  {
    return ((*std::forward<Self>(self)._outcome).value);
  }

  template <class Self>
  [[nodiscard]] constexpr decltype(auto) value(this Self&& self)
  {
    auto&& outcome = std::forward<Self>(self)._outcome;
    if constexpr (std::is_void_v<T>) {
      return std::forward<decltype(outcome)>(outcome).value();
    }
    else {
      return (std::forward<decltype(outcome)>(outcome).value().value);
    }
  }

  template <class Self>
  [[nodiscard]] constexpr decltype(auto) error(this Self&& self) noexcept
  {
    return std::forward<Self>(self)._outcome.error();
  }
};

} // namespace ryx

#endif // RYX_RESULT_HPP
