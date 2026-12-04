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

struct Transfer
{
  ManualEvent ready;
  int prefixes = 0;
  int fetches = 0;
  int transforms = 0;
  int writes = 0;
  std::optional<int> output;
};

ryx::task<std::expected<Owner, FetchError>> _fetch(int value, Transfer& transfer)
{
  ++transfer.fetches;
  co_await transfer.ready;
  if (value == 0) {
    co_return std::unexpected(FetchError::unavailable);
  }
  co_return std::make_unique<int>(value);
}

ryx::task<ryx::Result<Owner, bool>> _write(Owner& owner, Transfer& transfer)
{
  ++transfer.writes;
  co_return ryx::ok(std::move(owner));
}

StartedCoroutine _execute(int input, Transfer& transfer)
{
  auto plan =
      ryx::run<"ReadFailed">([&]() -> ryx::Result<int, bool> {
        ++transfer.prefixes;
        return ryx::ok(input);
      })
          .next<"FetchFailed">(
              [&](int value) -> ryx::task<std::expected<Owner, FetchError>> {
                auto fetched = co_await _fetch(value, transfer);
                co_return std::move(fetched).transform([&](Owner&& owner) {
                  ++transfer.transforms;
                  return std::move(owner);
                });
              })
          .next<"WriteFailed">(
              [&](Owner& owner) { return _write(owner, transfer); });

  check(transfer.prefixes == 0 && transfer.fetches == 0);
  auto result = co_await std::move(plan);
  auto mapped = std::move(result).transform([](Owner&& owner) { return *owner; });
  if (mapped) {
    transfer.output = *mapped;
  }
  else {
    check(
        check_alternative<ryx::Failure<"FetchFailed", FetchError>>(mapped.error())
            .cause == FetchError::unavailable);
  }
}

void moves_native_and_custom_payloads_through_suspension()
{
  Transfer transfer{};
  const auto pending = _execute(42, transfer);
  check(transfer.ready.has_waiter());
  check(transfer.prefixes == 1 && transfer.fetches == 1);
  check(transfer.transforms == 0 && transfer.writes == 0 && !transfer.output);
  transfer.ready.signal();
  check(pending.done() && !transfer.ready.has_waiter());
  check(transfer.transforms == 1 && transfer.writes == 1 && transfer.output == 42);
}

void skips_custom_async_stage_when_native_result_fails()
{
  Transfer transfer{};
  const auto pending = _execute(0, transfer);
  check(transfer.ready.has_waiter());
  check(transfer.prefixes == 1 && transfer.fetches == 1);
  check(transfer.transforms == 0 && transfer.writes == 0 && !transfer.output);
  transfer.ready.signal();
  check(pending.done() && !transfer.ready.has_waiter());
  check(transfer.transforms == 0 && transfer.writes == 0 && !transfer.output);
}

} // namespace

int main()
{
  moves_native_and_custom_payloads_through_suspension();
  skips_custom_async_stage_when_native_result_fails();
}
