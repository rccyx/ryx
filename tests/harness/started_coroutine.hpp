#ifndef RYX_TESTS_STARTED_COROUTINE_HPP
#define RYX_TESTS_STARTED_COROUTINE_HPP

#include <coroutine>
#include <exception>

// start immediately so a test can inspect the first suspension. keep the frame
// so scope exit can also exercise cancellation.
class StartedCoroutine
{
public:
  struct promise_type
  {
    StartedCoroutine get_return_object() noexcept
    {
      return StartedCoroutine(Handle::from_promise(*this));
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

  explicit StartedCoroutine(Handle frame) noexcept
      : _frame(frame)
  {
  }

public:
  StartedCoroutine(const StartedCoroutine&) = delete;
  StartedCoroutine& operator=(const StartedCoroutine&) = delete;
  ~StartedCoroutine()
  {
    _frame.destroy();
  }

  [[nodiscard]] bool done() const noexcept
  {
    return _frame.done();
  }
};

#endif // RYX_TESTS_STARTED_COROUTINE_HPP
