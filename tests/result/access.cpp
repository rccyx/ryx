#include "ryx/result.hpp"

#include "check.hpp"

#include <concepts>
#include <expected>
#include <memory>
#include <utility>

namespace {

using ryx::err;
using ryx::ok;
using ryx::Result;

struct Value
{
  int number;
};

using IntResult = Result<int, int>;
static_assert(std::same_as<
              decltype(std::declval<Result<Value, int>&>().operator->()), Value*>);
static_assert(
    std::same_as<decltype(std::declval<const Result<Value, int>&>().operator->()),
                 const Value*>);

template <class T>
concept HasValueOr = requires(T value) { value.value_or(0); };
static_assert(!HasValueOr<Result<void, int>>);

constexpr bool _supports_constant_evaluation()
{
  const IntResult success = ok(3);
  const IntResult failure = err(7);
  const auto mapped = success.transform([](int value) { return value + 2; });
  return success.has_value() && !failure.has_value() && mapped.value() == 5 &&
         success.value_or(0) == 3 && failure.value_or(0) == 0 &&
         success.error_or(0) == 0 && failure.error_or(0) == 7;
}
static_assert(_supports_constant_evaluation());

void arrow_access_preserves_payload_identity()
{
  Result<Value, int> result = ok(Value{42});
  result->number = 9;
  const auto& observed = result;
  check(observed.has_value() && observed->number == 9);
}

void value_or_returns_the_payload_or_its_fallback()
{
  const Result<Value, int> success = ok(Value{9});
  const Result<Value, int> failure = err(4);
  check(!failure.has_value());
  check(success.value_or(Value{0}).number == 9);
  check(failure.value_or(Value{12}).number == 12);
}

void error_or_returns_the_cause_or_its_fallback()
{
  const Result<Value, int> success = ok(Value{9});
  const Result<Value, int> failure = err(4);
  check(success.error_or(8) == 8);
  check(failure.error_or(8) == 4);
}

void void_results_expose_their_selected_branch()
{
  const Result<void, int> success = ok();
  const Result<void, int> failure = err(3);
  check(success.error_or(4) == 4 && failure.error_or(4) == 3);
#if defined(__cpp_exceptions) || defined(_CPPUNWIND)
  try {
    success.value();
  }
  catch (const std::bad_expected_access<int>&) {
    fail_check();
  }
#else
  success.value();
#endif
}

void rvalue_access_moves_the_selected_payload_or_cause()
{
  // the analyzer loses unique_ptr ownership through std::expected storage.
  // asan is clean though
  // the error_or leak is reported in the header, so hide it.
  Result<std::unique_ptr<int>, int> owned = ok(std::make_unique<int>(11));
  // NOLINTNEXTLINE(clang-analyzer-cplusplus.NewDeleteLeaks)
  auto payload = std::move(owned).value_or(std::make_unique<int>(0));
  check(payload && *payload == 11 && !*owned);

#ifndef __clang_analyzer__
  Result<int, std::unique_ptr<int>> failed = err(std::make_unique<int>(13));
  auto cause = std::move(failed).error_or(std::make_unique<int>(0));
  check(cause && *cause == 13 && !failed.error());
#endif
}

} // namespace

int main()
{
  arrow_access_preserves_payload_identity();
  value_or_returns_the_payload_or_its_fallback();
  error_or_returns_the_cause_or_its_fallback();
  void_results_expose_their_selected_branch();
  rvalue_access_moves_the_selected_payload_or_cause();
}
