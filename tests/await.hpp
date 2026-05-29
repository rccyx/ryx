#ifndef RYX_TESTS_AWAIT_HPP
#define RYX_TESTS_AWAIT_HPP

#include <coroutine>
#include <exception>
#include <utility>

class Run
{
public:
  struct promise_type
  {
    Run get_return_object() noexcept
    {
      return Run(Handle::from_promise(*this));
    }
    [[nodiscard]] std::suspend_never initial_suspend() const noexcept
    {
      return {};
    }
    [[nodiscard]] std::suspend_always final_suspend() const noexcept
    {
      return {};
    }
    void return_void() const noexcept {}
    void unhandled_exception() const noexcept
    {
      std::terminate();
    }
  };

private:
  using Handle = std::coroutine_handle<promise_type>;
  Handle _frame;

  explicit Run(Handle frame) noexcept
      : _frame(frame)
  {
  }

public:
  Run(const Run&) = delete;
  Run& operator=(const Run&) = delete;
  ~Run()
  {
    _frame.destroy();
  }

  [[nodiscard]] bool done() const noexcept
  {
    return _frame.done();
  }
};

struct Event
{
  struct Awaiter
  {
    Event& event;

    ~Awaiter()
    {
      event.waiting = {};
    }
    [[nodiscard]] bool await_ready() const noexcept
    {
      return false;
    }
    void await_suspend(std::coroutine_handle<> frame) noexcept
    {
      event.waiting = frame;
    }
    void await_resume() const noexcept {}
  };

  std::coroutine_handle<> waiting;

  Awaiter operator co_await() noexcept
  {
    return {*this};
  }
  void signal()
  {
    std::exchange(waiting, {}).resume();
  }
};

#endif // RYX_TESTS_AWAIT_HPP
