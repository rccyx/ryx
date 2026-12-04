#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <expected>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

namespace {

using Owner = std::unique_ptr<int>;
enum class FetchError
{
  unavailable
};

struct Observation
{
  int prefixes = 0;
  int fetches = 0;
  int transforms = 0;
  int writes = 0;
  std::optional<int> output;
};

ryx::task<std::expected<Owner, FetchError>> _fetch(int value, ManualEvent& event,
                                                   Observation& observed)
{
  ++observed.fetches;
  co_await event;
  if (value == 0) {
    co_return std::unexpected(FetchError::unavailable);
  }
  co_return std::make_unique<int>(value);
}

ryx::task<ryx::Result<Owner, bool>> _write(Owner& owner, Observation& observed)
{
  ++observed.writes;
  co_return ryx::ok(std::move(owner));
}

StartedCoroutine _execute(int input, ManualEvent& event, Observation& observed)
{
  auto plan =
      ryx::run<"ReadFailed">([&]() -> ryx::Result<int, bool> {
        ++observed.prefixes;
        return ryx::ok(input);
      })
          .next<"FetchFailed">(
              [&](int value) -> ryx::task<std::expected<Owner, FetchError>> {
                auto fetched = co_await _fetch(value, event, observed);
                co_return std::move(fetched).transform([&](Owner&& owner) {
                  ++observed.transforms;
                  return std::move(owner);
                });
              })
          .next<"WriteFailed">(
              [&](Owner& owner) { return _write(owner, observed); });

  check(observed.prefixes == 0 && observed.fetches == 0);
  auto result = co_await std::move(plan);
  auto mapped = std::move(result).transform([](Owner&& owner) { return *owner; });
  if (mapped) {
    observed.output = *mapped;
  }
  else {
    check(
        check_alternative<ryx::Failure<"FetchFailed", FetchError>>(mapped.error())
            .cause == FetchError::unavailable);
  }
}

void _moves_native_and_custom_payloads_through_suspension()
{
  ManualEvent event;
  Observation observed;
  const auto pending = _execute(42, event, observed);
  check(event.has_waiter() && observed.prefixes == 1 && observed.fetches == 1);
  check(observed.transforms == 0 && observed.writes == 0 && !observed.output);
  event.signal();
  check(pending.done() && !event.has_waiter());
  check(observed.transforms == 1 && observed.writes == 1 && observed.output == 42);
}

void _skips_custom_async_stage_when_native_result_fails()
{
  ManualEvent event;
  Observation observed;
  const auto pending = _execute(0, event, observed);
  check(event.has_waiter() && observed.prefixes == 1 && observed.fetches == 1);
  check(observed.transforms == 0 && observed.writes == 0 && !observed.output);
  event.signal();
  check(pending.done() && !event.has_waiter());
  check(observed.transforms == 0 && observed.writes == 0 && !observed.output);
}

} // namespace

int main()
{
  _moves_native_and_custom_payloads_through_suspension();
  _skips_custom_async_stage_when_native_result_fails();
}
