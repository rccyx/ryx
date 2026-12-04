#include "ryx/result.hpp"

#include "check.hpp"

#include <any>
#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace {

using ryx::err;
using ryx::ok;
using ryx::Result;

struct Value
{
  int number;
};

struct Immovable
{
  int number;

  explicit Immovable(int value)
      : number(value)
  {
  }
  Immovable(const Immovable&) = delete;
  Immovable(Immovable&&) = delete;
};

struct Category
{
  template <class T>
  constexpr auto operator()(T&&) const -> std::type_identity<T&&>
  {
    return {};
  }
};

template <class Arg> struct FallibleCategory
{
  template <class T> constexpr auto operator()(T&&) const
  {
    static_assert(std::same_as<T&&, Arg>);
    return Result<int, int>(ok(42));
  }
};

template <class Self, class Arg> constexpr bool _preserves_categories()
{
  using Mapped = decltype(std::declval<Self>().transform(Category{}));
  using Translated = decltype(std::declval<Self>().transform_error(Category{}));
  using Chained = decltype(std::declval<Self>().and_then(FallibleCategory<Arg>{}));
  using Recovered =
      decltype(std::declval<Self>().or_else(FallibleCategory<Arg>{}));
  return std::same_as<typename Mapped::value_type, std::type_identity<Arg>> &&
         std::same_as<typename Translated::error_type, std::type_identity<Arg>> &&
         std::same_as<Chained, Result<int, int>> &&
         std::same_as<Recovered, Result<int, int>>;
}

using IntResult = Result<int, int>;
static_assert(_preserves_categories<IntResult&, int&>());
static_assert(_preserves_categories<const IntResult&, const int&>());
static_assert(_preserves_categories<IntResult&&, int&&>());
static_assert(_preserves_categories<const IntResult&&, const int&&>());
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

void _observes_payload_and_supplies_fallbacks()
{
  Result<Value, int> result = ok(Value{42});
  result->number = 9;
  const auto& observed = result;
  check(observed.has_value() && observed->number == 9);
  check(observed.value_or(Value{0}).number == 9);
  check(observed.error_or(8) == 8);

  const Result<Value, int> failure = err(4);
  check(!failure.has_value());
  check(failure.value_or(Value{12}).number == 12);
  check(failure.error_or(8) == 4);

  Result<std::unique_ptr<int>, int> owned = ok(std::make_unique<int>(11));
  auto payload = std::move(owned).value_or(std::make_unique<int>(0));
  check(payload && *payload == 11 && !*owned);

  Result<int, std::unique_ptr<int>> failed = err(std::make_unique<int>(13));
  auto cause = std::move(failed).error_or(std::make_unique<int>(0));
  check(cause && *cause == 13 && !failed.error());
}

void _transforms_only_the_selected_branch()
{
  int values = 0;
  int errors = 0;
  const auto map = [&](int& value) {
    ++values;
    return std::to_string(++value);
  };
  const auto translate = [&](int& cause) {
    ++errors;
    return std::to_string(++cause);
  };

  IntResult success = ok(3);
  auto mapped = success.transform(map);
  static_assert(std::same_as<decltype(mapped), Result<std::string, int>>);
  check(mapped && *mapped == "4" && *success == 4);

  auto preserved = success.transform_error(translate);
  static_assert(std::same_as<decltype(preserved), Result<int, std::string>>);
  check(preserved && *preserved == 4 && errors == 0);

  IntResult failure = err(8);
  auto skipped = failure.transform(map);
  check(!skipped && skipped.error() == 8 && values == 1);

  auto translated = failure.transform_error(translate);
  check(!translated && translated.error() == "9" && errors == 1);
  check(failure.error() == 9);
}

void _composes_fallible_operations_and_recovers()
{
  int calls = 0;
  const auto next = [&](int value) -> std::expected<std::string, int> {
    ++calls;
    return std::to_string(value);
  };
  const auto recover = [&](int cause) -> Result<int, std::string> {
    ++calls;
    if (cause == 7) {
      return ok(99);
    }
    return err(std::string("unavailable"));
  };

  const IntResult success = ok(2);
  auto native = success.and_then(next);
  static_assert(std::same_as<decltype(native), std::expected<std::string, int>>);
  check(native && *native == "2" && calls == 1);
  auto preserved = success.or_else(recover);
  static_assert(std::same_as<decltype(preserved), Result<int, std::string>>);
  check(preserved && *preserved == 2 && calls == 1);

  const IntResult failure = err(7);
  auto skipped = failure.and_then(next);
  check(!skipped && skipped.error() == 7 && calls == 1);
  auto recovered = failure.or_else(recover);
  check(recovered && *recovered == 99 && calls == 2);
  auto unrecovered = IntResult(err(8)).or_else(recover);
  check(!unrecovered && unrecovered.error() == "unavailable" && calls == 3);

  auto custom = success.and_then(
      [](int value) -> Result<long, int> { return ok(static_cast<long>(value)); });
  static_assert(std::same_as<decltype(custom), Result<long, int>>);
  check(custom && *custom == 2);
  auto restored =
      failure.or_else([](int) -> std::expected<int, bool> { return 42; });
  static_assert(std::same_as<decltype(restored), std::expected<int, bool>>);
  check(restored && *restored == 42);
}

void _forwards_rvalue_payloads_and_causes()
{
  using Owner = std::unique_ptr<int>;
  auto mapped = Result<Owner, bool>(ok(std::make_unique<int>(5)))
                    .transform([](Owner&& owner) { return std::move(owner); });
  check(mapped && *mapped && **mapped == 5);

  auto translated =
      Result<int, Owner>(err(std::make_unique<int>(6)))
          .transform_error([](Owner&& cause) { return std::move(cause); });
  check(!translated && translated.error() && *translated.error() == 6);

  auto forwarded =
      Result<Owner, int>(ok(std::make_unique<int>(7)))
          .or_else([](int) -> std::expected<Owner, bool> { fail_check(); });
  check(forwarded && *forwarded && **forwarded == 7);

  auto skipped =
      Result<int, Owner>(err(std::make_unique<int>(8)))
          .and_then([](int) -> std::expected<long, Owner> { fail_check(); });
  check(!skipped && skipped.error() && *skipped.error() == 8);

  auto preserved =
      Result<Owner, int>(ok(std::make_unique<int>(9))).transform_error([](int) {
        return false;
      });
  check(preserved && *preserved && **preserved == 9);
}

void _composes_void_without_synthetic_payloads()
{
  int calls = 0;
  const Result<void, int> success = ok();
  const Result<void, int> failure = err(3);

  auto value = success.transform([&] {
    ++calls;
    return 42;
  });
  static_assert(std::same_as<decltype(value), IntResult>);
  check(value && *value == 42 && calls == 1);

  auto unit = value.transform([&](int&) { ++calls; });
  static_assert(std::same_as<decltype(unit), Result<void, int>>);
  check(unit.has_value() && calls == 2);

  auto skipped = failure.transform([&] { ++calls; });
  check(!skipped && skipped.error() == 3 && calls == 2);

  auto native = success.and_then([&]() -> std::expected<void, int> {
    ++calls;
    return {};
  });
  check(native.has_value() && calls == 3);
  auto recovered = failure.or_else([&](int cause) -> Result<void, bool> {
    check(cause == 3);
    ++calls;
    return ok();
  });
  check(recovered.has_value() && calls == 4);
  auto preserved =
      success.or_else([](int) -> Result<void, bool> { fail_check(); });
  check(preserved.has_value());

  auto translated =
      failure.transform_error([](int cause) { return std::to_string(cause); });
  check(!translated && translated.error() == "3");
  check(success.error_or(4) == 4 && failure.error_or(4) == 3);
  success.value();
}

void _constructs_immovable_transform_outputs_directly()
{
  auto success =
      IntResult(ok(42)).transform([](int value) { return Immovable(value); });
  static_assert(std::same_as<decltype(success), Result<Immovable, int>>);
  check(success && success->number == 42);

  auto failure = IntResult(err(17)).transform_error(
      [](int cause) { return Immovable(cause); });
  static_assert(std::same_as<decltype(failure), Result<int, Immovable>>);
  check(!failure && failure.error().number == 17);
}

void _keeps_permissive_payloads_and_errors_distinct()
{
  auto mapped =
      IntResult(ok(42)).transform([](int value) { return std::any(value); });
  check(mapped && std::any_cast<int>(&*mapped) &&
        *std::any_cast<int>(&*mapped) == 42);
  auto translated =
      std::move(mapped).transform_error([](int cause) { return std::any(cause); });
  check(translated && std::any_cast<int>(&*translated) &&
        *std::any_cast<int>(&*translated) == 42);

  auto failure =
      IntResult(err(7)).transform([](int value) { return std::any(value); });
  check(!failure && failure.error() == 7);
}

} // namespace

int main()
{
  _observes_payload_and_supplies_fallbacks();
  _transforms_only_the_selected_branch();
  _composes_fallible_operations_and_recovers();
  _forwards_rvalue_payloads_and_causes();
  _composes_void_without_synthetic_payloads();
  _constructs_immovable_transform_outputs_directly();
  _keeps_permissive_payloads_and_errors_distinct();
}
