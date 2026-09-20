#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <any>
#include <cmath>
#include <concepts>
#include <cstdlib>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

namespace {

using Code = std::errc;
using ryx::err;
using ryx::ok;
using ryx::Result;

static_assert(!std::convertible_to<decltype(ok()), Result<std::any, Code>>);
static_assert(!std::convertible_to<decltype(ok(nullptr)), Result<void, Code>>);
static_assert(!std::convertible_to<decltype(err(0)), Result<int, Code>>);
static_assert(std::convertible_to<decltype(err(Code{})), Result<Code, Code>>);
static_assert(
    std::same_as<decltype(std::declval<Result<int, Code>&>().value()), int&>);
static_assert(
    std::same_as<decltype(std::declval<Result<int, Code>>().value()), int&&>);

template <class T, class Check> void _check_payload(T value, Check verify)
{
  using Outcome = Result<bool, std::variant<ryx::Failure<"SeedFailed", Code>,
                                            ryx::Failure<"CheckFailed", Code>>>;
  const auto outcome =
      ryx::run<"SeedFailed">(
          [&]() -> Result<T, Code> { return ok(std::move(value)); })
          .template and_then<"CheckFailed">([&](T& payload) -> Result<bool, Code> {
            return ok(verify(payload));
          })
          .resolve();
  static_assert(std::same_as<decltype(outcome), const Outcome>);
  check(outcome && *outcome);
}

void _void_stage_passes_no_argument_and_failure_stops_chain()
{
  using Failure = ryx::Failure<"NullFailed", std::unique_ptr<int>>;
  const auto outcome =
      ryx::run<"VoidFailed">([]() -> Result<void, Code> { return ok(); })
          .and_then<"NullFailed">([]() -> Result<void, std::unique_ptr<int>> {
            return err(std::make_unique<int>(42));
          })
          .and_then<"PublishFailed">([]() -> Result<void, Code> { std::abort(); })
          .resolve();
  using Outcome =
      Result<void, std::variant<ryx::Failure<"VoidFailed", Code>, Failure,
                                ryx::Failure<"PublishFailed", Code>>>;
  static_assert(std::same_as<decltype(outcome), const Outcome>);
  check(!outcome);
  check(*check_alternative<Failure>(outcome.error()).cause == 42);
}

ryx::task<Result<void, Code>> _ready()
{
  co_return ok();
}

Run _async_void()
{
  auto pending =
      ryx::run<"ReadyFailed">(_ready)
          .and_then<"ReadFailed">([]() -> std::expected<int, Code> { return 42; })
          .resolve();
  using Outcome = Result<int, std::variant<ryx::Failure<"ReadyFailed", Code>,
                                           ryx::Failure<"ReadFailed", Code>>>;
  static_assert(std::same_as<decltype(pending), ryx::task<Outcome>>);
  const auto outcome = co_await std::move(pending);
  check(outcome && *outcome == 42);
}

void _unwraps_payload_before_type_erasure()
{
  const Result<std::any, Code> erased = ok(42);
  check(erased && std::any_cast<int>(&*erased) != nullptr);
}

void _same_payload_and_cause_types_keep_distinct_branches()
{
  const Result<Code, Code> success = ok(Code::invalid_argument);
  const Result<Code, Code> failure = err(Code::invalid_argument);
  check(success && *success == Code::invalid_argument);
  check(!failure && failure.error() == Code::invalid_argument);
}

template <class T, class Verify>
void _check_expected_payload(const T& payload, Verify verify)
{
  auto outcome =
      ryx::run<"StartFailed">([] { return std::expected<void, bool>{}; })
          .template and_then<"PayloadFailed">(
              [&payload] { return std::expected<T, bool>(payload); })
          .template and_then<"VerifyFailed">([verify](T& value) {
            return std::expected<bool, bool>(std::invoke(verify, value));
          })
          .resolve();

  static_assert(std::same_as<typename decltype(outcome)::value_type, bool>);
  check(outcome && *outcome);
}

void _preserves_expected_payloads()
{
  _check_expected_payload(false, [](bool value) { return !value; });
  _check_expected_payload(0, [](int value) { return value == 0; });
  _check_expected_payload(
      -0.0, [](double value) { return value == 0.0 && std::signbit(value); });
  _check_expected_payload(std::numeric_limits<double>::quiet_NaN(),
                          [](double value) { return std::isnan(value); });
  _check_expected_payload(std::string{},
                          [](const std::string& value) { return value.empty(); });
  _check_expected_payload(std::optional<int>{},
                          [](const std::optional<int>& value) { return !value; });
  _check_expected_payload(static_cast<int*>(nullptr),
                          [](const int* value) { return value == nullptr; });
}

} // namespace

int main()
{
  _check_payload(0, [](int value) { return value == 0; });
  _check_payload(false, [](bool value) { return !value; });
  _check_payload(std::string_view{},
                 [](std::string_view value) { return value.empty(); });
  _check_payload(static_cast<int*>(nullptr),
                 [](const int* value) { return value == nullptr; });
  _check_payload(std::optional<int>{}, [](const auto& value) { return !value; });
  _check_payload(std::nan(""), [](double value) { return std::isnan(value); });
  _check_payload(std::make_unique<int>(42),
                 [](const auto& value) { return *value == 42; });
  _void_stage_passes_no_argument_and_failure_stops_chain();
  check(_async_void().done());
  _preserves_expected_payloads();
  _unwraps_payload_before_type_erasure();
  _same_payload_and_cause_types_keep_distinct_branches();
}
