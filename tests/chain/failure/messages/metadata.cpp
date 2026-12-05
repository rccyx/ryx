#include "ryx/ryx.hpp"

#include "check.hpp"

#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

using Error = std::unique_ptr<int>;
using Fault = ryx::Failure<"ReadFailed", Error, "Unable to read">;

static_assert(Fault::tag() == "ReadFailed");
static_assert(Fault::msg() == "Unable to read");
static_assert(ryx::Failure<"ReadFailed", Error>::msg().empty());
static_assert(sizeof(Fault) == sizeof(ryx::Failure<"ReadFailed", Error>));
static_assert(alignof(Fault) == alignof(ryx::Failure<"ReadFailed", Error>));

template <class T>
concept HasResult = requires(T&& plan) { std::move(plan).result(); };

template <class T>
concept HasAndThen = requires(T&& plan) {
  std::move(plan).template and_then<"Removed">(
      [](int x) { return std::expected<int, int>{x}; });
};

void described_failure_keeps_layout_and_context()
{
  const auto read = [] {
    return std::expected<int, int>{42};
  };
  using Plain = decltype(ryx::run<"ReadFailed">(read));
  using Described = decltype(ryx::run<"ReadFailed">(read).msg<"Unable to read">());
  static_assert(sizeof(Plain) == sizeof(Described));
  static_assert(alignof(Plain) == alignof(Described));
  static_assert(std::convertible_to<Described, Described::Outcome>);
  static_assert(!HasResult<Plain> && !HasAndThen<Plain>);

  auto plan =
      ryx::run<"ReadFailed">([cause = std::make_unique<int>(
                                  42)]() mutable -> std::expected<int, Error> {
        return std::unexpected(std::move(cause));
      })
          .ctx("before")
          .msg<"Unable to read">()
          .ctx("after");
  const ryx::Result outcome = std::move(plan);
  static_assert(std::same_as<decltype(outcome), const decltype(plan)::Outcome>);
  check(!outcome);
  const auto& failure =
      check_alternative<Fault::WithContext<std::tuple<std::string, std::string>>>(
          outcome.error());
  check(*failure.cause == 42);
  check(failure.ctx == std::tuple{"before", "after"});
}

} // namespace

int main()
{
  described_failure_keeps_layout_and_context();
}
