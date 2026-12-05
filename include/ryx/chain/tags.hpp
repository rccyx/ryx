#ifndef RYX_CHAIN_TAGS_HPP
#define RYX_CHAIN_TAGS_HPP

#include "ryx/chain/context.hpp"
#include "ryx/failure.hpp"
#include "ryx/result.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>
#include <variant>

namespace ryx::detail {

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
  template <class C>
  using WithContext = Tags<typename Entries::template WithContext<
      JoinedContext<C, typename Entries::ContextType>>...>;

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

} // namespace ryx::detail

#endif // RYX_CHAIN_TAGS_HPP
