#include "ryx/task.hpp"

#include "check.hpp"
#include "start_awaiting.hpp"

#include <memory>
#include <type_traits>
#include <utility>

namespace {

static_assert(!std::is_copy_constructible_v<ryx::task<int>>);
static_assert(std::is_move_constructible_v<ryx::task<int>>);

template <class T>
concept DirectlyAwaitable =
    requires(T&& pending) { std::forward<T>(pending).operator co_await(); };

static_assert(DirectlyAwaitable<ryx::task<int>>);
static_assert(!DirectlyAwaitable<ryx::task<int>&>);

struct LinkedOutput : ryx::detail::OutputLink<int>
{
};

ryx::task<int> _read_linked(int value, LinkedOutput link)
{
  check(link.output != nullptr);
  co_return value;
}

void promise_binds_output_in_coroutine_frame()
{
  int output = 0;
  const auto run = capture_awaited(_read_linked(42, {}), output);
  check(run.done() && output == 42);
}

ryx::task<void> _read_when_awaited(std::shared_ptr<int> value)
{
  check(*value == 42);
  co_return;
}

void move_assignment_releases_unstarted_frame()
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
  check(start_awaiting(std::move(pending)).done());
  check(replacement.expired());
}

void dropping_unawaited_task_releases_its_capture()
{
  auto value = std::make_shared<int>(42);
  const std::weak_ptr<int> retained = value;
  {
    auto pending = _read_when_awaited(std::move(value));
    check(!retained.expired());
  }
  check(retained.expired());
}

} // namespace

int main()
{
  promise_binds_output_in_coroutine_frame();
  move_assignment_releases_unstarted_frame();
  dropping_unawaited_task_releases_its_capture();
}
