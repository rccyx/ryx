#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <expected>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

constexpr std::string_view THROWN_MESSAGE = "reading from a closed stream";

ryx::task<void> _throw_after_signal(ManualEvent& event)
{
  co_await event;
  throw std::runtime_error(std::string(THROWN_MESSAGE));
}

StartedCoroutine _observe_exception(ryx::task<void> pending, bool& caught)
{
  try {
    co_await std::move(pending);
  }
  catch (const std::runtime_error& error) {
    caught = error.what() == THROWN_MESSAGE;
  }
  co_return;
}

void _check_exception_after_signal(ManualEvent& event, ryx::task<void> pending)
{
  bool caught = false;
  const auto run = _observe_exception(std::move(pending), caught);
  check(event.has_waiter());
  check(!caught);
  event.signal();
  check(run.done());
  check(caught);
}

void await_rethrows_a_stage_exception()
{
  ManualEvent stage_event;
  bool completed = false;
  _check_exception_after_signal(
      stage_event,
      ryx::run<"ReadFailed">([&]() -> ryx::task<std::expected<void, std::errc>> {
        co_await _throw_after_signal(stage_event);
        co_return std::expected<void, std::errc>{};
      }).match([&] { completed = true; }, ryx::on<"ReadFailed">([&](auto&) {
                 completed = true;
               })));
  check(!completed);
}

void await_rethrows_a_handler_exception()
{
  ManualEvent handler_event;
  bool completed = false;
  _check_exception_after_signal(
      handler_event,
      ryx::run<"ReadFailed">([]() -> std::expected<void, std::errc> {
        return std::unexpected(std::errc::io_error);
      }).match([&] { completed = true; }, ryx::on<"ReadFailed">([&](auto&) {
                 return _throw_after_signal(handler_event);
               })));
  check(!completed);
}

StartedCoroutine _observe_direct_await_exception(ManualEvent& event, bool& caught)
{
  try {
    static_cast<void>(co_await ryx::run<"ReadFailed">(
        [&]() -> ryx::task<std::expected<void, std::errc>> {
          co_await _throw_after_signal(event);
          co_return std::expected<void, std::errc>{};
        }));
  }
  catch (const std::runtime_error& error) {
    caught = error.what() == THROWN_MESSAGE;
  }
  co_return;
}

void direct_await_rethrows_stage_exception()
{
  ManualEvent event{};
  bool caught = false;
  const auto run = _observe_direct_await_exception(event, caught);
  check(event.has_waiter());
  check(!caught);
  event.signal();
  check(run.done());
  check(caught);
}

} // namespace

int main()
{
  // cppcheck misses the coroutine's catch when tracing the throw.
  // cppcheck-suppress throwInEntryPoint
  await_rethrows_a_stage_exception();
  await_rethrows_a_handler_exception();
  direct_await_rethrows_stage_exception();
}
