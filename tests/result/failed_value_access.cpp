#include "ryx/ryx.hpp"

#include "check.hpp"
#include "check_throws.hpp"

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

} // namespace

int main()
{
  value_throws_with_the_tagged_error();
}
