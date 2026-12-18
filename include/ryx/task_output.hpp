#ifndef RYX_TASK_OUTPUT_HPP
#define RYX_TASK_OUTPUT_HPP

#include "ryx/held.hpp"

#include <cassert>
#include <cstddef>
#include <exception>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace ryx::detail {

// the output and exception cannot both be consumed, so they share one slot.
template <class T> class TaskOutput
{
  enum class State : unsigned char
  {
    empty,
    value,
    exception
  };

  static constexpr std::size_t SIZE = sizeof(T) > sizeof(std::exception_ptr)
                                          ? sizeof(T)
                                          : sizeof(std::exception_ptr);
  alignas(T) alignas(std::exception_ptr) std::byte _storage[SIZE];
  State _state = State::empty;

public:
  struct Stored
  {
  };

  TaskOutput() noexcept;
  TaskOutput(const TaskOutput&) = delete;
  TaskOutput& operator=(const TaskOutput&) = delete;

  ~TaskOutput()
  {
    _reset();
  }

  void return_value([[maybe_unused]] Stored stored) noexcept
  {
    assert(_state == State::value);
  }

  template <class U> void return_value(U&& output)
  {
    store([&] { return T(std::forward<U>(output)); });
  }

  template <class Fn> Stored store(Fn&& fn)
  {
    ::new (static_cast<void*>(_storage)) T(std::forward<Fn>(fn)());
    _state = State::value;
    return {};
  }

  void unhandled_exception() noexcept
  {
    _reset();
    ::new (static_cast<void*>(_storage))
        std::exception_ptr(std::current_exception());
    _state = State::exception;
  }

  T take()
  {
    if (_state == State::exception) {
      std::rethrow_exception(_get<std::exception_ptr>());
    }
    assert(_state == State::value);
    return T(std::move(_get<T>()));
  }

private:
  template <class U> U& _get() noexcept
  {
    return *std::launder(reinterpret_cast<U*>(_storage));
  }

  void _reset() noexcept
  {
    if (_state == State::exception) {
      std::destroy_at(&_get<std::exception_ptr>());
    }
    else if (_state == State::value) {
      std::destroy_at(&_get<T>());
    }
    _state = State::empty;
  }
};

// value-initialization must leave the storage untouched.
template <class T> TaskOutput<T>::TaskOutput() noexcept = default;

// trivial values already omit the lifetime flag, so keep that representation.
template <class T>
  requires std::is_trivially_destructible_v<T>
class TaskOutput<T>
{
  Held<T> _value;
  std::exception_ptr _exception;

public:
  struct Stored
  {
  };

  void return_value([[maybe_unused]] Stored stored) noexcept {}

  template <class U> void return_value(U&& output)
  {
    store([&] { return T(std::forward<U>(output)); });
  }

  template <class Fn> Stored store(Fn&& fn)
  {
    _value.construct(std::forward<Fn>(fn));
    return {};
  }

  void unhandled_exception() noexcept
  {
    _exception = std::current_exception();
  }

  T take()
  {
    if (_exception) {
      std::rethrow_exception(_exception);
    }
    return T(std::move(_value.get()));
  }
};

template <> class TaskOutput<void>
{
  std::exception_ptr _exception;

public:
  void return_void() noexcept {}

  void unhandled_exception() noexcept
  {
    _exception = std::current_exception();
  }

  void take()
  {
    if (_exception) {
      std::rethrow_exception(_exception);
    }
  }
};

} // namespace ryx::detail

#endif // RYX_TASK_OUTPUT_HPP
