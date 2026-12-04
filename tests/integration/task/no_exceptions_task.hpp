#ifndef RYX_TESTS_NO_EXCEPTIONS_TASK_HPP
#define RYX_TESTS_NO_EXCEPTIONS_TASK_HPP

#include "ryx/task.hpp"

#include <cstddef>

std::size_t no_exceptions_promise_size();
ryx::task<int> task_from_no_exceptions();

#endif // RYX_TESTS_NO_EXCEPTIONS_TASK_HPP
