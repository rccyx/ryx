#ifndef RYX_RESULT_HPP
#define RYX_RESULT_HPP

#include "ryx/result/value.hpp" // IWYU pragma: export

#include <concepts>
#include <expected>
#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace ryx {

template <class T, class E> class [[nodiscard]] Result
{
  template <class, class> friend class Result;
  static_assert(std::is_destructible_v<std::unexpected<E>>);
  using Stored = std::conditional_t<std::is_void_v<T>, void, detail::OkValue<T>>;
  using StoredError = detail::OkValue<E>; // isolate permissive error conversions
  std::expected<Stored, StoredError> _expected;
  template <class Self>
  static constexpr bool CAN_FORWARD_VALUE = [] {
    if constexpr (std::is_void_v<T>) {
      return true;
    }
    else {
      return std::is_constructible_v<T, decltype(*std::declval<Self>())>;
    }
  }();

  template <class Fn>
  constexpr Result([[maybe_unused]] detail::FromInvoke place, Fn&& fn)
      : _expected(std::invoke(std::forward<Fn>(fn)))
  {
  }

public:
  using value_type = T;
  using error_type = E;
  template <class... Args>
    requires std::constructible_from<T, Args&&...>
  constexpr explicit Result([[maybe_unused]] std::in_place_t place, Args&&... args)
      : _expected(std::in_place, std::in_place, std::forward<Args>(args)...)
  {
  }

  constexpr explicit Result([[maybe_unused]] std::in_place_t place)
    requires std::is_void_v<T>
      : _expected(std::in_place)
  {
  }

  template <class... Args>
    requires std::constructible_from<E, Args&&...>
  constexpr explicit Result([[maybe_unused]] std::unexpect_t failure,
                            Args&&... args)
      : _expected(std::unexpect, std::in_place, std::forward<Args>(args)...)
  {
  }

  template <class U>
    requires std::constructible_from<T, U&&>
  constexpr Result(detail::OkValue<U>&& wrapped)
      : Result(std::in_place, std::move(wrapped.payload))
  {
  }

  template <class U>
    requires std::is_copy_constructible_v<U> && std::constructible_from<T, U&&>
  constexpr Result(const detail::OkValue<U>& wrapped)
      : Result(std::in_place, detail::_copy_input<T>(wrapped.payload))
  {
  }

  constexpr Result([[maybe_unused]] detail::OkValue<void> wrapped)
    requires std::is_void_v<T>
      : _expected(std::in_place)
  {
  }

  template <class G>
    requires std::constructible_from<E, G&&>
  constexpr Result(std::unexpected<G>&& failure)
      : Result(std::unexpect, std::move(failure).error())
  {
  }

  template <class G>
    requires std::is_copy_constructible_v<G> && std::constructible_from<E, G&&>
  constexpr Result(const std::unexpected<G>& failure)
      : Result(std::unexpect, detail::_copy_input<E>(failure.error()))
  {
  }

  [[nodiscard]] constexpr explicit operator bool() const noexcept
  {
    return has_value();
  }

  [[nodiscard]] constexpr bool has_value() const noexcept
  {
    return _expected.has_value();
  }

  template <class Self>
  [[nodiscard]] constexpr decltype(auto) operator*(this Self&& self) noexcept
    requires(!std::is_void_v<T>)
  {
    return ((*std::forward<Self>(self)._expected).payload);
  }

  template <class Self>
  [[nodiscard]] constexpr auto operator->(this Self&& self) noexcept
    requires(!std::is_void_v<T>)
  {
    return std::addressof(*self);
  }

  template <class Self>
  [[nodiscard]] constexpr decltype(auto) value(this Self&& self)
  {
    if (!self) {
      detail::_bad_value_access(std::forward<Self>(self).error());
    }
    if constexpr (std::is_void_v<T>) {
      return;
    }
    else {
      return *std::forward<Self>(self);
    }
  }

  template <class Self>
  [[nodiscard]] constexpr decltype(auto) error(this Self&& self) noexcept
  {
    return (std::forward<Self>(self)._expected.error().payload);
  }

  template <class U = std::remove_cv_t<T>>
  [[nodiscard]] constexpr T value_or(U&& fallback) const&
    requires(!std::is_void_v<T>)
  {
    static_assert(std::is_copy_constructible_v<T>);
    static_assert(std::is_convertible_v<U, T>);
    return *this ? **this : static_cast<T>(std::forward<U>(fallback));
  }

  template <class U = std::remove_cv_t<T>>
      [[nodiscard]] constexpr T value_or(U&& fallback) &&
      requires(!std::is_void_v<T>) {
        static_assert(std::is_move_constructible_v<T>);
        static_assert(std::is_convertible_v<U, T>);
        return *this ? *std::move(*this)
                     : static_cast<T>(std::forward<U>(fallback));
      }

      template <class Self, class G = E>
      [[nodiscard]] constexpr E error_or(this Self&& self, G&& fallback)
  {
    return detail::_error_or(std::forward<Self>(self), std::forward<G>(fallback));
  }

  template <class Self, class Fn>
    requires std::is_constructible_v<E, decltype(std::declval<Self>().error())>
  [[nodiscard]] constexpr auto and_then(this Self&& self, Fn&& fn)
  {
    using Next = std::remove_cvref_t<decltype(_invoke_value(
        std::forward<Self>(self), std::forward<Fn>(fn)))>;
    static_assert(detail::IS_RESULT<Next>,
                  "ryx and_then requires a Result or std::expected");
    static_assert(std::is_same_v<typename Next::error_type, E>,
                  "ryx and_then requires the same error type");
    if (self) {
      return _invoke_value(std::forward<Self>(self), std::forward<Fn>(fn));
    }
    return Next(std::unexpect, std::forward<Self>(self).error());
  }

  template <class Self, class Fn>
    requires CAN_FORWARD_VALUE<Self>
  [[nodiscard]] constexpr auto or_else(this Self&& self, Fn&& fn)
  {
    using Next = std::remove_cvref_t<
        std::invoke_result_t<Fn, decltype(std::declval<Self>().error())>>;
    static_assert(detail::IS_RESULT<Next>,
                  "ryx or_else requires a Result or std::expected");
    static_assert(std::is_same_v<typename Next::value_type, T>,
                  "ryx or_else requires the same value type");
    if (!self) {
      return std::invoke(std::forward<Fn>(fn), std::forward<Self>(self).error());
    }
    if constexpr (std::is_void_v<T>) {
      return Next(std::in_place);
    }
    else {
      return Next(std::in_place, *std::forward<Self>(self));
    }
  }

  template <class Self, class Fn>
    requires std::is_constructible_v<E, decltype(std::declval<Self>().error())>
  [[nodiscard]] constexpr auto transform(this Self&& self, Fn&& fn)
  {
    using U = std::remove_cv_t<decltype(_invoke_value(std::forward<Self>(self),
                                                      std::forward<Fn>(fn)))>;
    static_assert(std::is_void_v<U> ||
                      (std::is_object_v<U> && !std::is_array_v<U>),
                  "ryx transform requires an object or void value");
    using Next = Result<U, E>;
    using Output = typename Next::Stored;
    // construct the new payload directly, including immovable values
    const auto convert = [&](auto&&... values) -> Output {
      if constexpr (std::is_void_v<U>) {
        std::invoke(std::forward<Fn>(fn),
                    std::forward<decltype(values)>(values).payload...);
      }
      else {
        return Output(detail::FromInvoke{}, std::forward<Fn>(fn),
                      std::forward<decltype(values)>(values).payload...);
      }
    };
    return Next(detail::FromInvoke{}, [&] {
      return std::forward<Self>(self)._expected.transform(convert);
    });
  }

  template <class Self, class Fn>
    requires CAN_FORWARD_VALUE<Self>
  [[nodiscard]] constexpr auto transform_error(this Self&& self, Fn&& fn)
  {
    using G = std::remove_cv_t<
        std::invoke_result_t<Fn, decltype(std::declval<Self>().error())>>;
    using Next = Result<T, G>;
    using Output = typename Next::StoredError;
    return Next(detail::FromInvoke{}, [&] {
      return std::forward<Self>(self)._expected.transform_error(
          [&](auto&& stored) -> Output {
            return Output(detail::FromInvoke{}, std::forward<Fn>(fn),
                          std::forward<decltype(stored)>(stored).payload);
          });
    });
  }

private:
  template <class Self, class Fn>
  static constexpr decltype(auto) _invoke_value(Self&& self, Fn&& fn)
  {
    if constexpr (std::is_void_v<T>) {
      return std::invoke(std::forward<Fn>(fn));
    }
    else {
      return std::invoke(std::forward<Fn>(fn), *std::forward<Self>(self));
    }
  }
};

} // namespace ryx

#endif // RYX_RESULT_HPP
