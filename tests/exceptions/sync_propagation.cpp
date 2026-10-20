#include "ryx/ryx.hpp"

#include "check.hpp"

#include <exception>
#include <expected>
#include <functional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

namespace {

template <class Exception, class Fn> Exception _check_throws(Fn&& action)
{
  try {
    std::invoke(std::forward<Fn>(action));
  }
  catch (const Exception& error) {
    return error;
  }
  check(false);
  std::unreachable();
}

void _passes_thrown_stage_exceptions_to_the_caller()
{
  _check_throws<std::invalid_argument>([] {
    ryx::run<"ParseFailed">([]() -> std::expected<int, std::errc> {
      return std::stoi("invalid");
    }).match([](int&) { check(false); }, ryx::on<"ParseFailed">([](auto&) {
               check(false);
             }));
  });
}

void _can_catch_a_third_party_exception_as_a_tagged_failure()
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
  _check_throws<std::invalid_argument>(
      [&] { std::rethrow_exception(failure.cause); });
}

void _value_throws_with_the_tagged_error()
{
  auto plan = ryx::run<"ParseFailed">([]() -> ryx::Result<int, std::errc> {
    return ryx::err(std::errc::invalid_argument);
  });
  const decltype(plan)::Outcome outcome(std::move(plan));
  using Error = typename decltype(outcome)::error_type;
  const auto thrown = _check_throws<std::bad_expected_access<Error>>(
      [&] { static_cast<void>(outcome.value()); });

  const auto& failure =
      check_alternative<ryx::Failure<"ParseFailed", std::errc>>(thrown.error());
  check(failure.cause == std::errc::invalid_argument);
}

} // namespace

int main()
{
  _passes_thrown_stage_exceptions_to_the_caller();
  _can_catch_a_third_party_exception_as_a_tagged_failure();
  _value_throws_with_the_tagged_error();
}
