#ifndef RYX_CHAIN_MATCH_HPP
#define RYX_CHAIN_MATCH_HPP

#include "ryx/attributes.hpp"
#include "ryx/chain/callback.hpp"
#include "ryx/chain/tags.hpp"
#include "ryx/failure.hpp"

#include <concepts>
#include <string_view>
#include <type_traits>
#include <utility>

namespace ryx::detail {

template <FixedString Tag, class Fn> struct Arm
{
  static constexpr auto TAG = Tag;

  RYX_NO_UNIQUE_ADDRESS Fn fn;

  static constexpr std::string_view tag() noexcept
  {
    return Tag.view();
  }

  template <class E, FixedString Message, class Context>
  decltype(auto) operator()(Failure<Tag, E, Message, Context>& failure)
  {
    static_assert(std::is_invocable_v<Fn&, Failure<Tag, E, Message, Context>&>,
                  "ryx error handler must accept its tagged failure type");
    return _invoke(fn, failure);
  }
};

template <class... Arms> struct MatchArms : Arms...
{
  using Arms::operator()...;
};

template <class Fn, class Value> struct ValueArm
{
  RYX_NO_UNIQUE_ADDRESS Fn fn;

  decltype(auto) operator()(Value& value)
  {
    return _invoke(fn, value);
  }
};

template <class OnValue, class OnFailure> struct Terminal
{
  RYX_NO_UNIQUE_ADDRESS OnValue on_value;
  RYX_NO_UNIQUE_ADDRESS OnFailure on_failure;
};

template <class OnValue, class... Errors> struct MatchReturn
{
  using Value = typename CompletionOf<OnValue>::Value;
  static constexpr bool ASYNC =
      CompletionOf<OnValue>::ASYNC || (CompletionOf<Errors>::ASYNC || ...);
  static_assert((std::same_as<Value, typename CompletionOf<Errors>::Value> && ...),
                "ryx match arms must return the same type");
};

template <class Input, class Ok, class MatchArms, class... Faults>
auto _match_return(Tags<Faults...>)
    -> MatchReturn<decltype(_invoke(std::declval<Ok&>(), std::declval<Input&>())),
                   std::invoke_result_t<MatchArms&, Faults&>...>;

} // namespace ryx::detail

#endif // RYX_CHAIN_MATCH_HPP
