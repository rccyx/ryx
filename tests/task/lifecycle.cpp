#include "ryx/ryx.hpp"

#include "await.hpp"
#include "check.hpp"

#include <cstdlib>
#include <exception>
#include <expected>
#include <memory>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

#ifdef RYX_NO_EXCEPTIONS_OBJECT
#  include <cstddef>

std::size_t task_promise_size();
ryx::task<int> task_from_no_exceptions();
#endif

namespace {

static_assert(!std::is_copy_constructible_v<ryx::task<int>>);
static_assert(std::is_move_constructible_v<ryx::task<int>>);

Run _wait(ryx::task<void>& pending)
{
  co_await std::move(pending);
  co_return;
}

ryx::task<void> _read_after_signal(Event& event, const std::shared_ptr<int>& value)
{
  co_await event;
  check(*value == 42);
  co_return;
}

void _destroying_suspended_terminal_releases_values_and_unregisters_waiter()
{
  Event event;
  std::weak_ptr<int> retained;
  auto pending =
      ryx::run<"OpenFailed">([&] {
        auto value = std::make_shared<int>(42);
        retained = value;
        return std::expected<std::shared_ptr<int>, bool>(std::move(value));
      })
          .match(
              [&](const auto& value) { return _read_after_signal(event, value); },
              ryx::on<"OpenFailed">([](auto&) { check(false); }));

  check(retained.expired());
  check(!event.waiting);
  {
    const auto run = _wait(pending);
    check(!run.done());
    check(static_cast<bool>(event.waiting));
    check(!retained.expired());
  }
  check(!event.waiting);
  check(retained.expired());
}

ryx::task<void> _read_when_awaited(std::shared_ptr<int> value)
{
  check(*value == 42);
  co_return;
}

void _move_assignment_releases_unstarted_frame()
{
  auto first = std::make_shared<int>(42);
  auto second = std::make_shared<int>(42);
  const std::weak_ptr<int> previous = first;
  const std::weak_ptr<int> replacement = second;
  auto pending = _read_when_awaited(std::move(first));
  check(!previous.expired());
  pending = _read_when_awaited(std::move(second));
  check(previous.expired());
  check(!replacement.expired());
  check(_wait(pending).done());
  check(replacement.expired());
}

void _dropping_unawaited_task_releases_its_capture()
{
  auto value = std::make_shared<int>(42);
  const std::weak_ptr<int> retained = value;
  {
    auto pending = _read_when_awaited(std::move(value));
    check(!retained.expired());
  }
  check(retained.expired());
}

void _exit_on_terminate()
{
  std::set_terminate([] { std::_Exit(91); });
}

void _terminate_from_match()
{
  ryx::run<"ReadFailed">([]() -> std::expected<void, std::errc> {
    return std::unexpected(std::errc::io_error);
  }).match([] { check(false); }, ryx::on<"ReadFailed">([](const auto& failure) {
             check(failure.cause == std::errc::io_error);
             _exit_on_terminate();
             std::terminate();
           }));
}

void _await_consumed_task()
{
  auto pending = _read_when_awaited(std::make_shared<int>(42));
  check(_wait(pending).done());
  _exit_on_terminate();
  check(_wait(pending).done());
}

#ifdef RYX_NO_EXCEPTIONS_OBJECT
Run _await_task_from_other_translation_unit()
{
  check(co_await task_from_no_exceptions() == 42);
  co_return;
}
#endif

} // namespace

int main(int argc, char** argv)
{
  if (argc == 2) {
    const std::string_view action = argv[1];
    if (action == "--terminate") {
      _terminate_from_match();
    }
    else if (action == "--await-moved") {
      _await_consumed_task();
    }
    return 2;
  }
  _destroying_suspended_terminal_releases_values_and_unregisters_waiter();
  _move_assignment_releases_unstarted_frame();
  _dropping_unawaited_task_releases_its_capture();
#ifdef RYX_NO_EXCEPTIONS_OBJECT
  check(task_promise_size() == sizeof(ryx::task<int>::promise_type));
  check(_await_task_from_other_translation_unit().done());
#endif
}
