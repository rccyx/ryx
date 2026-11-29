#ifndef RYX_TESTS_RESUME_AWAITED_HPP
#define RYX_TESTS_RESUME_AWAITED_HPP

#include "check.hpp"
#include "manual_event.hpp"
#include "start_awaiting.hpp"

#include <optional>
#include <utility>

template <class T, class Awaitable>
T resume_awaited(ManualEvent& event, Awaitable pending)
{
  check(!event.has_waiter());
  std::optional<T> output;
  const auto run = capture_awaited(std::move(pending), output);
  check(event.has_waiter() && !output);
  event.signal();
  check(run.done());
  if (!output) {
    fail_check();
  }
  return std::move(*output);
}

#endif // RYX_TESTS_RESUME_AWAITED_HPP
