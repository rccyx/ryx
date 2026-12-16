#include "ryx/ryx.hpp"

#include "check.hpp"
#include "check_throws.hpp"

#include <exception>
#include <expected>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace {

void passes_thrown_stage_exceptions_to_the_caller()
{
  static_cast<void>(check_throws<std::invalid_argument>([] {
    ryx::run<"ParseFailed">([]() -> std::expected<int, std::errc> {
      return std::stoi("invalid");
    }).match([](int&) { check(false); }, ryx::on<"ParseFailed">([](auto&) {
               check(false);
             }));
  }));
}

void can_catch_a_third_party_exception_as_a_tagged_failure()
{
  auto plan =
      ryx::run<"ParseFailed">([]() -> ryx::Result<int, std::exception_ptr> {
        try {
          return ryx::ok(std::stoi("invalid"));
        }
        catch (const std::invalid_argument&) {
          return ryx::err(std::current_exception());
        }
      });
  const decltype(plan)::Outcome outcome(std::move(plan));
  check(!outcome);
  const auto& failure =
      check_alternative<ryx::Failure<"ParseFailed", std::exception_ptr>>(
          outcome.error());
  static_cast<void>(check_throws<std::invalid_argument>(
      [&] { std::rethrow_exception(failure.cause); }));
}

} // namespace

int main()
{
  passes_thrown_stage_exceptions_to_the_caller();
  can_catch_a_third_party_exception_as_a_tagged_failure();
}
