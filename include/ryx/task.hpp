#ifndef RYX_TASK_HPP
#define RYX_TASK_HPP

#include "ryx/task_output.hpp"

#include <coroutine>
#include <exception>
#include <utility>

namespace ryx {

namespace detail {

template <class T> struct OutputLink
{
  TaskOutput<T>* output = nullptr;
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

    promise_type() noexcept = default;

    template <class Chain>
    promise_type([[maybe_unused]] Chain& chain,
                 detail::OutputLink<T>& link) noexcept
    {
      link.output = this;
    }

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
  };

private:
  class Awaiter
  {
  private:
    Handle _frame{};

  public:
    Awaiter() noexcept = default;

    explicit Awaiter(Handle frame) noexcept
        : _frame(frame)
    {
    }
    Awaiter(const Awaiter&) = delete;
    Awaiter& operator=(const Awaiter&) = delete;
    Awaiter& operator=(Awaiter&& other) noexcept
    {
      if (this != &other) {
        reset();
        _frame = std::exchange(other._frame, {});
      }
      return *this;
    }

    ~Awaiter()
    {
      reset();
    }

    [[nodiscard]] explicit operator bool() const noexcept
    {
      return static_cast<bool>(_frame);
    }

    void reset() noexcept
    {
      if (_frame) {
        std::exchange(_frame, {}).destroy();
      }
    }

    [[nodiscard]] bool await_ready() const noexcept
    {
      return false;
    }

    // clang can discard the parent frame's live awaiter when this transfer is
    // inlined.
#ifdef __clang__
    [[gnu::noinline]]
#endif
    Handle await_suspend(std::coroutine_handle<> parent) noexcept
    {
      _frame.promise().continuation = parent;
      return _frame;
    }

    T await_resume()
    {
      return _frame.promise().take();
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
