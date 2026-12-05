#include "ryx/ryx.hpp"

#include "check.hpp"

#include <concepts>
#include <expected>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {

enum class ReadError
{
  unavailable,
  invalid,
  exhausted
};

enum class ConfigError
{
  unavailable
};

struct ReadPolicy
{
  int input;
  bool recover;
};

struct Observation
{
  int transforms = 0;
  int validations = 0;
  int recoveries = 0;
  int translations = 0;
  int writes = 0;
};

using ReadFailure =
    ryx::Failure<"ReadFailed", ConfigError, "configuration unavailable",
                 std::tuple<std::string>>;
using WriteFailure =
    ryx::Failure<"WriteFailed", bool, "", std::tuple<std::string>>;
using Outcome = ryx::Result<std::string, std::variant<ReadFailure, WriteFailure>>;

auto _configuration(ReadPolicy policy, Observation& observed)
{
  return ryx::run<"ReadFailed">([=, &observed] {
           const std::expected<int, ReadError> raw =
               policy.input == 0 ? std::expected<int, ReadError>(
                                       std::unexpect, ReadError::unavailable)
                                 : std::expected<int, ReadError>(policy.input);

           return raw
               .transform([&](int value) {
                 ++observed.transforms;
                 return std::to_string(value);
               })
               .and_then([&](std::string value)
                             -> std::expected<std::string, ReadError> {
                 ++observed.validations;
                 if (value.starts_with('-')) {
                   return std::unexpected(ReadError::invalid);
                 }
                 return value;
               })
               .or_else(
                   [&](ReadError cause) -> std::expected<std::string, ReadError> {
                     ++observed.recoveries;
                     check(cause == ReadError::unavailable ||
                           cause == ReadError::invalid);
                     if (policy.recover) {
                       return "backup";
                     }
                     return std::unexpected(ReadError::exhausted);
                   })
               .transform_error([&](ReadError cause) {
                 ++observed.translations;
                 check(cause == ReadError::exhausted);
                 return ConfigError::unavailable;
               });
         })
      .msg<"configuration unavailable">()
      .next<"WriteFailed">(
          [&](std::string& value) -> std::expected<std::string, bool> {
            ++observed.writes;
            return value + ":saved";
          })
      .ctx("loading configuration");
}

void native_monadic_success_preserves_value_and_skips_recovery()
{
  Observation observed;
  auto plan = _configuration({.input = 42, .recover = false}, observed);
  static_assert(std::same_as<decltype(plan)::Outcome, Outcome>);
  check(observed.transforms == 0 && observed.writes == 0);

  Outcome result = std::move(plan);
  check(result && *result == "42:saved");
  check(observed.transforms == 1 && observed.validations == 1);
  check(observed.recoveries == 0 && observed.translations == 0);
  check(observed.writes == 1);
}

void native_recovery_resumes_the_pipeline()
{
  Observation observed;
  Outcome result = _configuration({.input = 0, .recover = true}, observed);
  check(result && *result == "backup:saved");
  check(observed.transforms == 0 && observed.validations == 0);
  check(observed.recoveries == 1 && observed.translations == 0);
  check(observed.writes == 1);
}

void native_failure_translation_preserves_stage_identity()
{
  Observation observed;
  Outcome result = _configuration({.input = -1, .recover = false}, observed);
  check(!result);
  const auto& failure = check_alternative<ReadFailure>(result.error());
  check(failure.tag() == "ReadFailed");
  check(failure.msg() == "configuration unavailable");
  check(failure.cause == ConfigError::unavailable);
  check(failure.ctx == std::tuple{"loading configuration"});
  check(observed.transforms == 1 && observed.validations == 1);
  check(observed.recoveries == 1 && observed.translations == 1);
  check(observed.writes == 0);
}

void native_extraction_and_fallbacks_can_feed_fallible_stages()
{
  const ryx::Result result =
      ryx::run<"ReadFailed">([]() -> std::expected<int, ReadError> {
        const std::expected<int, ReadError> missing =
            ryx::err(ReadError::unavailable);
        check(!missing.has_value());
        check(missing.error_or(ReadError::invalid) == ReadError::unavailable);
        return missing.value_or(8080);
      }).next<"ValidateFailed">([](int port) -> ryx::Result<int, bool> {
        return ryx::ok(port + 1);
      });
  check(result && result.value() == 8081);
}

} // namespace

int main()
{
  native_monadic_success_preserves_value_and_skips_recovery();
  native_recovery_resumes_the_pipeline();
  native_failure_translation_preserves_stage_identity();
  native_extraction_and_fallbacks_can_feed_fallible_stages();
}
