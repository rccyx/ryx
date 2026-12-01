#include "ryx/ryx.hpp"

#include "check.hpp"
#include "manual_event.hpp"
#include "started_coroutine.hpp"

#include <expected>
#include <memory>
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

void _await_rethrows_stage_and_handler_exceptions()
{
  ManualEvent stage_event;
  _check_exception_after_signal(
      stage_event,
      ryx::run<"ReadFailed">([&]() -> ryx::task<std::expected<void, std::errc>> {
        co_await _throw_after_signal(stage_event);
        co_return std::expected<void, std::errc>{};
      }).match([] { check(false); }, ryx::on<"ReadFailed">([](auto&) {
                 check(false);
               })));

  ManualEvent handler_event;
  _check_exception_after_signal(
      handler_event,
      ryx::run<"ReadFailed">([]() -> std::expected<void, std::errc> {
        return std::unexpected(std::errc::io_error);
      }).match([] { check(false); }, ryx::on<"ReadFailed">([&](auto&) {
                 return _throw_after_signal(handler_event);
               })));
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

void _direct_await_rethrows_stage_exception()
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

struct FailOnExit
{
  ~FailOnExit() noexcept(false)
  {
    throw std::runtime_error(std::string(THROWN_MESSAGE));
  }
};

ryx::task<std::unique_ptr<int>> _throw_after_return()
{
  const FailOnExit guard;
  co_return std::make_unique<int>(42);
}

StartedCoroutine _observe_exception_after_output()
{
  bool caught = false;
  try {
    static_cast<void>(co_await _throw_after_return());
  }
  catch (const std::runtime_error& error) {
    caught = error.what() == THROWN_MESSAGE;
  }
  check(caught);
}

} // namespace

int main()
{
  // cppcheck misses the coroutine's catch when tracing the throw.
  // cppcheck-suppress throwInEntryPoint
  _await_rethrows_stage_and_handler_exceptions();
  _direct_await_rethrows_stage_exception();
  check(_observe_exception_after_output().done());
}
