#ifndef RYX_TESTS_MANUAL_EVENT_HPP
#define RYX_TESTS_MANUAL_EVENT_HPP

#include "check.hpp"

#include <coroutine>
#include <utility>

// resume on demand so a test can inspect the suspended frame without a scheduler.
class ManualEvent
{
  struct Awaiter
  {
    ManualEvent& event;

    ~Awaiter()
    {
      event._waiting = {};
    }
    [[nodiscard]] bool await_ready() const noexcept
    {
      return false;
    }
    void await_suspend(std::coroutine_handle<> frame) noexcept
    {
      check(!event.has_waiter());
      event._waiting = frame;
    }
    void await_resume() const noexcept {}
  };

  std::coroutine_handle<> _waiting;

public:
  [[nodiscard]] bool has_waiter() const noexcept
  {
    return static_cast<bool>(_waiting);
  }

  Awaiter operator co_await() noexcept
  {
    return {*this};
  }

  void signal()
  {
    check(has_waiter());
    std::exchange(_waiting, {}).resume();
  }
};

#endif // RYX_TESTS_MANUAL_EVENT_HPP
