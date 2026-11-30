#ifndef RYX_TASK_HPP
#define RYX_TASK_HPP

#include <cassert>
#include <coroutine>
#include <exception>
#include <optional>
#include <utility>

namespace ryx {

namespace detail {

template <class T> class TaskOutput
{
  std::optional<T> _value;

public:
  template <class U> void return_value(U&& output)
  {
    _value.emplace(std::forward<U>(output));
  }

  T take()
  {
    assert(_value.has_value());
    return std::move(*_value);
  }
};

template <> struct TaskOutput<void>
{
  void return_void() noexcept {}
  void take() const noexcept {}
};

struct ResumeContinuation
{
  [[nodiscard]] bool await_ready() const noexcept
  {
    return false;
  }

  template <class Promise>
  [[nodiscard]] std::coroutine_handle<>
  await_suspend(std::coroutine_handle<Promise> frame) const noexcept
  {
    return frame.promise().continuation;
  }

  void await_resume() const noexcept {}
};

} // namespace detail

template <class T> class [[nodiscard]] task
{
public:
  struct promise_type;
  using Handle = std::coroutine_handle<promise_type>;

  struct promise_type : detail::TaskOutput<T>
  {
    std::coroutine_handle<> continuation = std::noop_coroutine();
    // keep the promise layout identical across translation units
    std::exception_ptr exception;

    task get_return_object() noexcept
    {
      return task(Handle::from_promise(*this));
    }

    [[nodiscard]] std::suspend_always initial_suspend() const noexcept
    {
      return {};
    }

    [[nodiscard]] detail::ResumeContinuation final_suspend() const noexcept
    {
      return {};
    }

    void unhandled_exception() noexcept
    {
      exception = std::current_exception();
    }
  };

private:
  class Awaiter
  {
  private:
    Handle _frame;

  public:
    explicit Awaiter(Handle frame) noexcept
        : _frame(frame)
    {
    }
    Awaiter(const Awaiter&) = delete;
    Awaiter& operator=(const Awaiter&) = delete;
    ~Awaiter()
    {
      _frame.destroy();
    }

    [[nodiscard]] bool await_ready() const noexcept
    {
      return false;
    }

    Handle await_suspend(std::coroutine_handle<> parent) noexcept
    {
      _frame.promise().continuation = parent;
      return _frame;
    }

    T await_resume()
    {
      auto& promise = _frame.promise();
      if (promise.exception) {
        std::rethrow_exception(promise.exception);
      }
      return promise.take();
    }
  };

  Handle _frame;

  explicit task(Handle frame) noexcept
      : _frame(frame)
  {
  }

public:
  task(task&& other) noexcept
      : _frame(std::exchange(other._frame, {}))
  {
  }

  task& operator=(task&& other) noexcept
  {
    if (this != &other) {
      _destroy_frame();
      _frame = std::exchange(other._frame, {});
    }
    return *this;
  }

  ~task()
  {
    _destroy_frame();
  }

  auto operator co_await() && noexcept
  {
    if (!_frame) {
      std::terminate();
    }
    return Awaiter(std::exchange(_frame, {}));
  }

private:
  void _destroy_frame() noexcept
  {
    if (static_cast<bool>(_frame)) {
      _frame.destroy();
    }
  }
};

} // namespace ryx

#endif // RYX_TASK_HPP
