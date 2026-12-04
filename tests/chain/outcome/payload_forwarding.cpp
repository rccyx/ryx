#include "ryx/ryx.hpp"

#include "check.hpp"

#include <cmath>
#include <concepts>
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
using ryx::ok;
using ryx::Result;

template <class T, class Check> void _check_payload(T value, Check verify)
{
  using Outcome = Result<bool, std::variant<ryx::Failure<"SeedFailed", Code>,
                                            ryx::Failure<"CheckFailed", Code>>>;
  auto plan =
      ryx::run<"SeedFailed">([&]() -> Result<T, Code> {
        return ok(std::move(value));
      }).template next<"CheckFailed">([&](T& payload) -> Result<bool, Code> {
        return ok(verify(payload));
      });
  static_assert(std::same_as<typename decltype(plan)::Outcome, Outcome>);
  const Outcome outcome(std::move(plan));
  check(outcome && *outcome);
}

template <class T, class Verify>
void _check_expected_payload(const T& payload, Verify verify)
{
  auto plan = ryx::run<"StartFailed">([] { return std::expected<void, bool>{}; })
                  .template next<"PayloadFailed">(
                      [&payload] { return std::expected<T, bool>(payload); })
                  .template next<"VerifyFailed">([verify](T& value) {
                    return std::expected<bool, bool>(std::invoke(verify, value));
                  });

  using Outcome = typename decltype(plan)::Outcome;
  static_assert(std::same_as<typename Outcome::value_type, bool>);
  const Outcome outcome(std::move(plan));
  check(outcome && *outcome);
}

void preserves_expected_payloads()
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

void forwards_payloads_without_interpreting_their_values()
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
}

} // namespace

int main()
{
  forwards_payloads_without_interpreting_their_values();
  preserves_expected_payloads();
}
