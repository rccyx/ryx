#ifndef RYX_RYX_HPP
#define RYX_RYX_HPP

#include "ryx/chain/callback.hpp"
#include "ryx/chain/chain.hpp"
#include "ryx/chain/match.hpp"
#include "ryx/chain/stage.hpp"
#include "ryx/failure.hpp" // IWYU pragma: export
#include "ryx/result.hpp"  // IWYU pragma: export
#include "ryx/task.hpp"    // IWYU pragma: export

#include <type_traits>
#include <utility>

namespace ryx {

template <class Tail, class Context>
Result(detail::Chain<Tail, Context>&&)
    -> Result<typename detail::Chain<Tail, Context>::Payload,
              typename detail::Chain<Tail, Context>::Outcome::error_type>;

template <FixedString Tag, class Fn> [[nodiscard]] auto run(Fn&& fn)
{
  using Operation = detail::Tagged<Tag, std::decay_t<Fn>, detail::ValueSlot<void>>;
  using FirstStage = detail::Stage<detail::Start, Operation>;
  return detail::Chain<FirstStage>::build(detail::Start{}, std::forward<Fn>(fn));
}

template <FixedString Tag, auto Fn> [[nodiscard]] auto run()
{
  return run<Tag>(detail::StaticCall<Fn>{});
}

template <FixedString Tag, class Fn> [[nodiscard]] auto on(Fn&& fn)
{
  return detail::Arm<Tag, std::decay_t<Fn>>{std::forward<Fn>(fn)};
}

} // namespace ryx

#endif // RYX_RYX_HPP
