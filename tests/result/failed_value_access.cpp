#include "ryx/ryx.hpp"

#include "check.hpp"
#include "check_throws.hpp"

#include <any>
#include <expected>
#include <system_error>
#include <utility>

namespace {

void value_throws_with_the_tagged_error()
{
  auto plan = ryx::run<"ParseFailed">([]() -> ryx::Result<int, std::errc> {
    return ryx::err(std::errc::invalid_argument);
  });
  const decltype(plan)::Outcome outcome(std::move(plan));
  using Error = typename decltype(outcome)::error_type;
  const auto thrown = check_throws<std::bad_expected_access<Error>>(
      [&] { static_cast<void>(outcome.value()); });

  const auto& failure =
      check_alternative<ryx::Failure<"ParseFailed", std::errc>>(thrown.error());
  check(failure.cause == std::errc::invalid_argument);
}

void value_preserves_the_original_type_erased_error()
{
  const ryx::Result<std::any, std::any> outcome = ryx::err(std::any(17));
  const auto thrown = check_throws<std::bad_expected_access<std::any>>(
      [&] { static_cast<void>(outcome.value()); });
  const auto* cause = std::any_cast<int>(&thrown.error());
  check(cause != nullptr && *cause == 17);
}

} // namespace

int main()
{
  value_throws_with_the_tagged_error();
  value_preserves_the_original_type_erased_error();
}
