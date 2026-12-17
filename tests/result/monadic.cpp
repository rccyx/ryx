#include "ryx/result.hpp"

#include "check.hpp"

#include <concepts>
#include <expected>
#include <memory>
#include <string>
#include <utility>

namespace {

using ryx::err;
using ryx::ok;
using ryx::Result;

using IntResult = Result<int, int>;

template <class Arg> struct FallibleCategory
{
  template <class T> constexpr auto operator()([[maybe_unused]] T&& value) const
  {
    static_assert(std::same_as<T&&, Arg>);
    return Result<int, int>(ok(42));
  }
};

template <class Self, class Arg> constexpr bool _preserves_categories()
{
  using Chained = decltype(std::declval<Self>().and_then(FallibleCategory<Arg>{}));
  using Recovered =
      decltype(std::declval<Self>().or_else(FallibleCategory<Arg>{}));
  return std::same_as<Chained, Result<int, int>> &&
         std::same_as<Recovered, Result<int, int>>;
}

static_assert(_preserves_categories<IntResult&, int&>());
static_assert(_preserves_categories<const IntResult&, const int&>());
static_assert(_preserves_categories<IntResult&&, int&&>());
static_assert(_preserves_categories<const IntResult&&, const int&&>());

void composes_fallible_operations_and_recovers()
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

void bypassed_callbacks_forward_move_only_values()
{
  using Owner = std::unique_ptr<int>;
  auto forwarded =
      Result<Owner, int>(ok(std::make_unique<int>(7)))
          .or_else([](int) -> std::expected<Owner, bool> { fail_check(); });
  check(forwarded && *forwarded && **forwarded == 7);

  auto skipped =
      Result<int, Owner>(err(std::make_unique<int>(8)))
          .and_then([](int) -> std::expected<long, Owner> { fail_check(); });
  check(!skipped && skipped.error() && *skipped.error() == 8);
}

void composes_void_without_synthetic_payloads()
{
  int calls = 0;
  const Result<void, int> success = ok();
  const Result<void, int> failure = err(3);

  auto native = success.and_then([&]() -> std::expected<void, int> {
    ++calls;
    return {};
  });
  check(native.has_value() && calls == 1);
  auto recovered = failure.or_else([&](int cause) -> Result<void, bool> {
    check(cause == 3);
    ++calls;
    return ok();
  });
  check(recovered.has_value() && calls == 2);
  auto preserved =
      success.or_else([](int) -> Result<void, bool> { fail_check(); });
  check(preserved.has_value());
}

} // namespace

int main()
{
  composes_fallible_operations_and_recovers();
  bypassed_callbacks_forward_move_only_values();
  composes_void_without_synthetic_payloads();
}
