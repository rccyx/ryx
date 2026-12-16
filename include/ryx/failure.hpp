#ifndef RYX_FAILURE_HPP
#define RYX_FAILURE_HPP

#include "ryx/attributes.hpp"

#include <cstddef>
#include <string_view>
#include <tuple>

namespace ryx {

template <std::size_t N> struct FixedString
{
  char text[N]{};

  consteval FixedString(const char (&literal)[N])
  {
    for (std::size_t i = 0; i < N; ++i) {
      text[i] = literal[i];
    }
  }

  [[nodiscard]] constexpr std::string_view view() const noexcept
  {
    return {text, N - 1};
  }
};

template <FixedString Tag, class E, FixedString Message = "",
          class Context = std::tuple<>>
struct Failure
{
  static constexpr auto TAG = Tag;

  E cause;
  RYX_NO_UNIQUE_ADDRESS Context ctx;

  using ContextType = Context;
  template <class C> using WithContext = Failure<Tag, E, Message, C>;

  [[nodiscard]] static constexpr std::string_view tag() noexcept
  {
    return TAG.view();
  }

  [[nodiscard]] static constexpr std::string_view msg() noexcept
  {
    return Message.view();
  }
};

} // namespace ryx

#endif // RYX_FAILURE_HPP
