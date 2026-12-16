#include "ryx/ryx.hpp"

#include "check.hpp"
#include "lifetime_probe.hpp"
#include "manual_event.hpp"
#include "start_awaiting.hpp"

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <utility>

namespace {

void cancels_between_async_boundaries()
{
  ManualEvent first{};
  ManualEvent second{};
  int alive = 0;
  bool suffix = false;
  auto chain =
      ryx::run<"OwnerFailed">(
          [&] { return std::expected<LifetimeProbe, bool>(std::in_place, alive); })
          .next<"FirstFailed">(
              [&](LifetimeProbe& owner) -> ryx::task<std::expected<int, bool>> {
                check(owner.alive == 1);
                co_await first;
                check(owner.alive == 1);
                co_return 2;
              })
          .next<"SecondFailed">(
              [&](int& value) -> ryx::task<std::expected<int, bool>> {
                check(value == 2 && alive == 1);
                co_await second;
                co_return value + 1;
              })
          .next<"SuffixFailed">([&](int value) {
            suffix = true;
            return std::expected<std::size_t, bool>(
                static_cast<std::size_t>(value));
          });
  check(alive == 0 && !first.has_waiter() && !second.has_waiter());
  std::optional<decltype(chain)::Outcome> output;
  {
    const auto run = capture_awaited(chain, output);
    check(alive == 1 && first.has_waiter());
    first.signal();
    check(!first.has_waiter() && second.has_waiter());
    check(!run.done() && alive == 1 && !suffix && !output);
  }
  check(alive == 0 && !second.has_waiter() && !suffix && !output);
}

ryx::task<void> _read_after_signal(ManualEvent& event,
                                   const std::shared_ptr<int>& value)
{
  co_await event;
  check(*value == 42);
  co_return;
}

void destroying_suspended_terminal_releases_values_and_unregisters_waiter()
{
  ManualEvent event;
  std::weak_ptr<int> retained;
  bool failed = false;
  auto pending =
      ryx::run<"OpenFailed">([&] {
        auto value = std::make_shared<int>(42);
        retained = value;
        return std::expected<std::shared_ptr<int>, bool>(std::move(value));
      })
          .match(
              [&](const auto& value) { return _read_after_signal(event, value); },
              ryx::on<"OpenFailed">([&](auto&) { failed = true; }));

  check(retained.expired());
  check(!event.has_waiter());
  {
    const auto run = start_awaiting(std::move(pending));
    check(!run.done());
    check(event.has_waiter());
    check(!retained.expired());
  }
  check(!event.has_waiter());
  check(retained.expired() && !failed);
}

} // namespace

int main()
{
  cancels_between_async_boundaries();
  destroying_suspended_terminal_releases_values_and_unregisters_waiter();
}
