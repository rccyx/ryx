#ifndef RYX_CHAIN_CONTEXT_HPP
#define RYX_CHAIN_CONTEXT_HPP

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <class T>
using ContextValue =
    std::conditional_t<std::is_same_v<std::decay_t<T>, std::string_view> ||
                           std::is_same_v<std::decay_t<T>, const char*> ||
                           std::is_same_v<std::decay_t<T>, char*>,
                       std::string, std::decay_t<T>>;

// snapshot small character arrays without constructing an owning string until
// the failure is materialized. pointers and views still require eager ownership.
template <std::size_t N> struct InlineText
{
  // longer fields use the library's optimized C-string length routine;
  // an extra terminator also bounds reads of fully populated arrays.
  static constexpr bool USE_LENGTH = N > 16;
  char text[N + USE_LENGTH];

  explicit InlineText(const char (&source)[N]) noexcept
  {
    // copy the array representation, including any unused bytes after NUL.
    std::memcpy(text, source, N);
    if constexpr (USE_LENGTH) {
      text[N] = '\0';
    }
  }

  InlineText(const InlineText& other) noexcept
  {
    std::memcpy(text, other.text, sizeof(text));
  }

  InlineText& operator=(const InlineText& other) noexcept
  {
    if (this != &other) {
      std::memcpy(text, other.text, sizeof(text));
    }
    return *this;
  }

  [[nodiscard]] operator std::string_view() const noexcept
  {
    if constexpr (USE_LENGTH) {
      return {text, std::char_traits<char>::length(text)};
    }
    else {
      const auto* end = std::find(text, text + N, '\0');
      return {text, static_cast<std::size_t>(end - text)};
    }
  }
};

template <class T> using TextArray = std::remove_reference_t<T>;

template <class T>
inline constexpr bool INLINE_TEXT =
    std::is_array_v<TextArray<T>> && std::is_convertible_v<T, const char*> &&
    std::extent_v<TextArray<T>> != 0 && std::extent_v<TextArray<T>> <= 64;

template <class T>
using ContextStorage =
    std::conditional_t<INLINE_TEXT<T>, InlineText<std::extent_v<TextArray<T>>>,
                       ContextValue<T>>;

template <class T> struct MaterializedContext
{
  using Type = T;
};

template <std::size_t N> struct MaterializedContext<InlineText<N>>
{
  using Type = std::string;
};

template <class Tuple> struct ContextValuesOf;

template <class... T> struct ContextValuesOf<std::tuple<T...>>
{
  using Type = std::tuple<typename MaterializedContext<T>::Type...>;
};

template <class Tuple> using ContextValues = typename ContextValuesOf<Tuple>::Type;

template <class First, class Second> struct ContextJoin;

template <class... First, class... Second>
struct ContextJoin<std::tuple<First...>, std::tuple<Second...>>
{
  using Type = std::tuple<First..., Second...>;
};

template <class First, class Second>
using JoinedContext = typename ContextJoin<First, Second>::Type;

struct NoContext
{
  using Values = std::tuple<>;

  [[nodiscard]] auto references() const noexcept
  {
    return std::tuple<>{};
  }
  [[nodiscard]] Values take() const noexcept
  {
    return {};
  }
};

template <class Local, class Parent> struct Context
{
  using Values = JoinedContext<typename Parent::Values, ContextValues<Local>>;

  Local& local;
  [[no_unique_address]] Parent parent;

  // only concatenate references; each owned value is moved once into the fault.
  [[nodiscard]] auto references() const
  {
    return std::tuple_cat(parent.references(),
                          std::apply(
                              [](auto&... values) {
                                return std::forward_as_tuple(std::move(values)...);
                              },
                              local));
  }

  [[nodiscard]] Values take() const
  {
    return std::apply(
        [](auto&&... values) {
          return Values(std::forward<decltype(values)>(values)...);
        },
        references());
  }
};

template <class Local, class Parent>
[[nodiscard]] auto _extend_context(Local& local, Parent parent)
{
  if constexpr (std::tuple_size_v<Local> == 0) {
    return parent;
  }
  else {
    return Context<Local, Parent>{.local = local, .parent = parent};
  }
}

template <class Local, class Parent = NoContext>
using ContextScope =
    decltype(_extend_context(std::declval<Local&>(), std::declval<Parent>()));

} // namespace ryx::detail

#endif // RYX_CHAIN_CONTEXT_HPP
