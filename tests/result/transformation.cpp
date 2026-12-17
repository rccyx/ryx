#include "ryx/result.hpp"

#include "check.hpp"

#include <any>
#include <concepts>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>

namespace {

using ryx::err;
using ryx::ok;
using ryx::Result;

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
  constexpr auto operator()([[maybe_unused]] T&& value) const
      -> std::type_identity<T&&>
  {
    return {};
  }
};

using IntResult = Result<int, int>;

template <class Self, class Arg> constexpr bool _preserves_categories()
{
  using Mapped = decltype(std::declval<Self>().transform(Category{}));
  using Translated = decltype(std::declval<Self>().transform_error(Category{}));
  return std::same_as<typename Mapped::value_type, std::type_identity<Arg>> &&
         std::same_as<typename Translated::error_type, std::type_identity<Arg>>;
}

static_assert(_preserves_categories<IntResult&, int&>());
static_assert(_preserves_categories<const IntResult&, const int&>());
static_assert(_preserves_categories<IntResult&&, int&&>());
static_assert(_preserves_categories<const IntResult&&, const int&&>());

void transforms_only_the_selected_branch()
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

void constructs_immovable_transform_outputs_directly()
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

void transforms_forward_move_only_payloads_and_causes()
{
  using Owner = std::unique_ptr<int>;
  auto mapped = Result<Owner, bool>(ok(std::make_unique<int>(5)))
                    .transform([](Owner&& owner) { return std::move(owner); });
  check(mapped && *mapped && **mapped == 5);

  auto translated =
      Result<int, Owner>(err(std::make_unique<int>(6)))
          .transform_error([](Owner&& cause) { return std::move(cause); });
  check(!translated && translated.error() && *translated.error() == 6);

  auto preserved =
      Result<Owner, int>(ok(std::make_unique<int>(9))).transform_error([](int) {
        return false;
      });
  check(preserved && *preserved && **preserved == 9);
}

void transforms_between_void_and_payload_results()
{
  int calls = 0;
  const Result<void, int> success = ok();
  auto value = success.transform([&] {
    ++calls;
    return 42;
  });
  static_assert(std::same_as<decltype(value), IntResult>);
  check(value && *value == 42 && calls == 1);

  auto unit = value.transform([&](int&) { ++calls; });
  static_assert(std::same_as<decltype(unit), Result<void, int>>);
  check(unit.has_value() && calls == 2);
}

void transforms_preserve_a_failed_void_branch()
{
  const Result<void, int> failure = err(3);
  auto skipped = failure.transform([] { fail_check(); });
  check(!skipped && skipped.error() == 3);

  auto translated =
      failure.transform_error([](int cause) { return std::to_string(cause); });
  check(!translated && translated.error() == "3");
}

void keeps_permissive_payloads_and_errors_distinct()
{
  auto mapped =
      IntResult(ok(42)).transform([](int value) { return std::any(value); });
  check(mapped.has_value());
  const auto* payload = std::any_cast<int>(&*mapped);
  check(payload != nullptr && *payload == 42);
  auto translated =
      std::move(mapped).transform_error([](int cause) { return std::any(cause); });
  check(translated.has_value());
  const auto* retained = std::any_cast<int>(&*translated);
  check(retained != nullptr && *retained == 42);

  auto failure =
      IntResult(err(7)).transform([](int value) { return std::any(value); });
  check(!failure && failure.error() == 7);

  auto erased = std::move(failure).transform_error(
      [](int cause) { return std::any(cause); });
  static_assert(std::same_as<decltype(erased), Result<std::any, std::any>>);
  check(!erased);
  const auto* cause = std::any_cast<int>(&erased.error());
  check(cause != nullptr && *cause == 7);

  const auto copied = erased;
  auto moved = std::move(erased);
  check(!copied && !moved);
  const auto* copied_cause = std::any_cast<int>(&copied.error());
  const auto* moved_cause = std::any_cast<int>(&moved.error());
  check(copied_cause != nullptr && *copied_cause == 7);
  check(moved_cause != nullptr && *moved_cause == 7);

  auto fallback = translated.error_or(std::any(9));
  const auto* fallback_cause = std::any_cast<int>(&fallback);
  check(fallback_cause != nullptr && *fallback_cause == 9);
}

} // namespace

int main()
{
  transforms_only_the_selected_branch();
  constructs_immovable_transform_outputs_directly();
  transforms_forward_move_only_payloads_and_causes();
  transforms_between_void_and_payload_results();
  transforms_preserve_a_failed_void_branch();
  keeps_permissive_payloads_and_errors_distinct();
}
