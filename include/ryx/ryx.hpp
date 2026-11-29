#ifndef RYX_RYX_HPP
#define RYX_RYX_HPP

#include "ryx/detail/chain.hpp"
#include "ryx/detail/dispatch.hpp"
#include "ryx/detail/stage.hpp"
#include "ryx/failure.hpp" // IWYU pragma: export
#include "ryx/result.hpp"  // IWYU pragma: export
#include "ryx/task.hpp"    // IWYU pragma: export

#include <type_traits>
#include <utility>

namespace ryx {

template <class Pipeline, bool HasContext>
Result(detail::Chain<Pipeline, HasContext>&&)
    -> Result<typename detail::Chain<Pipeline, HasContext>::Payload,
              typename detail::Chain<Pipeline, HasContext>::Outcome::error_type>;

template <FixedString Tag, class Fn> [[nodiscard]] auto run(Fn&& fn)
{
  using Operation = detail::Tagged<Tag, std::decay_t<Fn>, detail::Slot<void>>;
  using Pipeline = detail::Stage<detail::Start, Operation>;
  return detail::Chain(
      Pipeline{.previous = {}, .operation = {std::forward<Fn>(fn)}});
}

template <FixedString Tag, class Fn> [[nodiscard]] auto on(Fn&& fn)
{
  return detail::Arm<Tag, std::decay_t<Fn>>{std::forward<Fn>(fn)};
}

} // namespace ryx

#endif // RYX_RYX_HPP
