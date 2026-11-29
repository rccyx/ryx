#include "ryx/ryx.hpp"

#include "check.hpp"
#include "lifetime_probe.hpp"
#include "manual_event.hpp"
#include "resume_awaited.hpp"
#include "start_awaiting.hpp"

#include <cstddef>
#include <expected>
#include <mutex>
#include <optional>
#include <utility>

namespace {

void _promotes_sync_prefix_with_immovable_value()
{
  auto pending =
      ryx::run<"CreateFailed">(
          [] { return std::expected<std::mutex, bool>(std::in_place); })
          .next<"LockFailed">([](std::mutex& mutex)
                                  -> ryx::task<std::expected<std::size_t, bool>> {
            const std::scoped_lock lock(mutex);
            co_return std::size_t{1};
          })
          .match([](std::size_t& size) { return size; },
                 ryx::on<"CreateFailed">([](auto&) { return std::size_t{0}; }),
                 ryx::on<"LockFailed">([](auto&) { return std::size_t{0}; }));

  std::optional<std::size_t> output;
  check(capture_awaited(std::move(pending), output).done());
  check(output == 1);
}

void _sync_suffix_retains_immovable_value_after_async()
{
  ManualEvent event{};
  int alive = 0;
  const auto fail = [](const auto&) {
    return std::size_t{0};
  };
  auto pending =
      ryx::run<"FetchFailed">([&]() -> ryx::task<std::expected<int, bool>> {
        co_await event;
        co_return 42;
      })
          .next<"OwnerFailed">([&](int value) {
            check(value == 42);
            return std::expected<LifetimeProbe, bool>(std::in_place, alive);
          })
          .next<"BorrowFailed">([](LifetimeProbe& value) {
            return std::expected<const int*, bool>(&value.alive);
          })
          .match(
              [](const int* count) {
                check(*count == 1);
                return std::size_t{42};
              },
              ryx::on<"FetchFailed">(fail), ryx::on<"OwnerFailed">(fail),
              ryx::on<"BorrowFailed">(fail));
  check(resume_awaited<std::size_t>(event, std::move(pending)) == 42);
  check(alive == 0);
}

} // namespace

int main()
{
  _promotes_sync_prefix_with_immovable_value();
  _sync_suffix_retains_immovable_value_after_async();
}
