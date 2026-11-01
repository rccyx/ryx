#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace {

struct Tracked
{
  int& alive;

  explicit Tracked(int& count)
      : alive(count)
  {
    ++alive;
  }
  Tracked(const Tracked&) = delete;
  Tracked& operator=(const Tracked&) = delete;
  ~Tracked()
  {
    --alive;
  }
};

constexpr std::string_view HELD_TEXT = "value held across terminal suspension";

ryx::task<std::expected<std::string_view, bool>> _fetch(Event& event,
                                                        const std::string& owned)
{
  co_await event;
  co_return std::string_view(owned);
}

Run _complete(ryx::task<std::size_t> pending, std::optional<std::size_t>& output)
{
  output = co_await std::move(pending);
  co_return;
}

std::size_t _resume_terminal(Event& event, ryx::task<std::size_t> pending)
{
  check(!event.waiting);
  std::optional<std::size_t> output;
  const auto run = _complete(std::move(pending), output);
  check(static_cast<bool>(event.waiting));
  check(!output);
  event.signal();
  check(run.done());
  if (!output) {
    std::abort();
  }
  return *output;
}

void _promotes_async_child_and_keeps_parent_storage_alive()
{
  Event event;
  auto pending =
      ryx::run<"OpenFailed">(
          [] { return std::expected<std::string, bool>("connection"); })
          .and_then([&](std::string& owned) {
            return ryx::run<"FetchFailed">([&] { return _fetch(event, owned); });
          })
          .and_then<"ParseFailed">([](std::string_view& text) {
            check(text == "connection");
            return std::expected<std::size_t, bool>(text.size());
          })
          .match([](std::size_t& size) { return size; },
                 ryx::on<"OpenFailed">([](auto&) { return std::size_t{0}; }),
                 ryx::on<"FetchFailed">([](auto&) { return std::size_t{0}; }),
                 ryx::on<"ParseFailed">([](auto&) { return std::size_t{0}; }));

  check(_resume_terminal(event, std::move(pending)) == 10);
}

ryx::task<std::size_t> _read_after_signal(Event& event, std::string_view text)
{
  co_await event;
  check(text == HELD_TEXT);
  co_return text.size();
}

void _awaits_async_success_before_releasing_values()
{
  Event event;
  auto pending =
      ryx::run<"ReadFailed">([]() -> ryx::task<std::expected<std::string, bool>> {
        co_return std::string(HELD_TEXT);
      })
          .match(
              [&](const std::string& text) {
                return _read_after_signal(event, text);
              },
              ryx::on<"ReadFailed">([](auto&) { return std::size_t{0}; }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(_resume_terminal(event, std::move(pending)) == HELD_TEXT.size());
}

void _async_failure_handler_promotes_sync_chain_and_owns_cause()
{
  Event event;
  auto pending = ryx::run<"ReadFailed">([]() -> std::expected<int, std::string> {
                   return std::unexpected(std::string(HELD_TEXT));
                 })
                     .match([](int&) { return std::size_t{0}; },
                            ryx::on<"ReadFailed">([&](const auto& failure) {
                              return _read_after_signal(event, failure.cause);
                            }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(_resume_terminal(event, std::move(pending)) == HELD_TEXT.size());
}

void _async_error_arm_keeps_sync_success_lazy()
{
  std::string_view publication;
  auto pending =
      ryx::run<"ReadFailed">([&] {
        publication = "read";
        return std::expected<std::size_t, bool>(42);
      })
          .match(
              [&](std::size_t rows) {
                check(publication == "read");
                publication = "published";
                return rows;
              },
              ryx::on<"ReadFailed">([](const auto&) -> ryx::task<std::size_t> {
                check(false);
                co_return 0;
              }));

  static_assert(std::same_as<decltype(pending), ryx::task<std::size_t>>);
  check(publication.empty());
  std::optional<std::size_t> rows;
  check(_complete(std::move(pending), rows).done());
  check(rows == 42);
  check(publication == "published");
}

void _promotes_sync_prefix_with_immovable_value()
{
  auto pending =
      ryx::run<"CreateFailed">(
          [] { return std::expected<std::mutex, bool>(std::in_place); })
          .and_then<"LockFailed">(
              [](std::mutex& mutex)
                  -> ryx::task<std::expected<std::size_t, bool>> {
                const std::scoped_lock lock(mutex);
                co_return std::size_t{1};
              })
          .match([](std::size_t& size) { return size; },
                 ryx::on<"CreateFailed">([](auto&) { return std::size_t{0}; }),
                 ryx::on<"LockFailed">([](auto&) { return std::size_t{0}; }));

  std::optional<std::size_t> output;
  check(_complete(std::move(pending), output).done());
  check(output == 1);
}

// the awaiter must own the entire chain while its child is suspended.
template <class Chain>
Run _await_chain(Chain chain, std::optional<std::size_t>& output)
{
  auto outcome = co_await std::move(chain);
  check(static_cast<bool>(outcome));
  output = *outcome;
}

void _direct_await_keeps_intermediate_storage_alive()
{
  Event event{};
  std::optional<std::size_t> output;
  auto chain =
      ryx::run<"OpenFailed">(
          [] { return std::expected<std::string, bool>("connection"); })
          .and_then([&](std::string& owned) {
            return ryx::run<"FetchFailed">([&] { return _fetch(event, owned); });
          })
          .and_then<"ParseFailed">([](std::string_view& text) {
            check(text == "connection");
            return std::expected<std::size_t, bool>(text.size());
          });
  check(!event.waiting);
  const auto run = _await_chain(std::move(chain), output);
  check(static_cast<bool>(event.waiting));
  check(!output);
  event.signal();
  check(run.done());
  check(output == 10);
}

void _discarded_chain_does_not_execute()
{
  bool started = false;
  {
    auto chain = ryx::run<"StartFailed">([&] {
                   started = true;
                   return std::expected<int, bool>(42);
                 })
                     .and_then<"AsyncFailed">(
                         [](int value) -> ryx::task<std::expected<int, bool>> {
                           co_return value;
                         });
    check(!started);
    static_cast<void>(chain);
  }
  check(!started);
}

void _cancels_between_async_boundaries()
{
  Event first{};
  Event second{};
  int alive = 0;
  bool suffix = false;
  std::optional<std::size_t> output;
  auto chain = ryx::run<"OwnerFailed">([&] {
                 return std::expected<Tracked, bool>(std::in_place, alive);
               })
                   .and_then<"FirstFailed">(
                       [&](Tracked& owner) -> ryx::task<std::expected<int, bool>> {
                         check(owner.alive == 1);
                         co_await first;
                         check(owner.alive == 1);
                         co_return 2;
                       })
                   .and_then<"SecondFailed">(
                       [&](int& value) -> ryx::task<std::expected<int, bool>> {
                         check(value == 2 && alive == 1);
                         co_await second;
                         co_return value + 1;
                       })
                   .and_then<"SuffixFailed">([&](int value) {
                     suffix = true;
                     return std::expected<std::size_t, bool>(
                         static_cast<std::size_t>(value));
                   });
  check(alive == 0 && !first.waiting && !second.waiting);
  {
    const auto run = _await_chain(std::move(chain), output);
    check(alive == 1 && static_cast<bool>(first.waiting));
    first.signal();
    check(!first.waiting && static_cast<bool>(second.waiting));
    check(!run.done() && alive == 1 && !suffix && !output);
  }
  check(alive == 0 && !second.waiting && !suffix && !output);
}

void _sync_suffix_retains_immovable_value_after_async()
{
  Event event{};
  int alive = 0;
  const auto fail = [](const auto&) {
    return std::size_t{0};
  };
  auto pending =
      ryx::run<"FetchFailed">([&]() -> ryx::task<std::expected<int, bool>> {
        co_await event;
        co_return 42;
      })
          .and_then<"OwnerFailed">([&](int value) {
            check(value == 42);
            return std::expected<Tracked, bool>(std::in_place, alive);
          })
          .and_then<"BorrowFailed">([](Tracked& value) {
            return std::expected<const int*, bool>(&value.alive);
          })
          .match(
              [](const int* count) {
                check(*count == 1);
                return std::size_t{42};
              },
              ryx::on<"FetchFailed">(fail), ryx::on<"OwnerFailed">(fail),
              ryx::on<"BorrowFailed">(fail));
  check(_resume_terminal(event, std::move(pending)) == 42);
  check(alive == 0);
}

} // namespace

int main()
{
  _promotes_async_child_and_keeps_parent_storage_alive();
  _awaits_async_success_before_releasing_values();
  _async_failure_handler_promotes_sync_chain_and_owns_cause();
  _async_error_arm_keeps_sync_success_lazy();
  _promotes_sync_prefix_with_immovable_value();
  _direct_await_keeps_intermediate_storage_alive();
  _discarded_chain_does_not_execute();
  _cancels_between_async_boundaries();
  _sync_suffix_retains_immovable_value_after_async();
}
