#include "no_exceptions_task.hpp"

#include "ryx/task.hpp"

#include <cstddef>

#if defined(__cpp_exceptions)
#  error "the task producer must compile with exceptions disabled"
#endif

std::size_t no_exceptions_promise_size()
{
  return sizeof(ryx::task<int>::promise_type);
}

ryx::task<int> task_from_no_exceptions()
{
  co_return 42;
}
