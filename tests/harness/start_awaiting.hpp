#ifndef RYX_TESTS_START_AWAITING_HPP
#define RYX_TESTS_START_AWAITING_HPP

#include "started_coroutine.hpp"

#include <utility>

template <class Awaitable> StartedCoroutine start_awaiting(Awaitable pending)
{
  co_await std::move(pending);
  co_return;
}

template <class Awaitable, class Output>
StartedCoroutine capture_awaited(Awaitable pending, Output& output)
{
  output = co_await std::move(pending);
  co_return;
}

#endif // RYX_TESTS_START_AWAITING_HPP
