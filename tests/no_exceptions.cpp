#include "ryx/task.hpp"

#include <cstddef>

std::size_t task_promise_size();
ryx::task<int> task_from_no_exceptions();

std::size_t task_promise_size()
{
  return sizeof(ryx::task<int>::promise_type);
}

ryx::task<int> task_from_no_exceptions()
{
  co_return 42;
}
