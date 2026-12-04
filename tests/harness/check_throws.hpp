#ifndef RYX_TESTS_CHECK_THROWS_HPP
#define RYX_TESTS_CHECK_THROWS_HPP

#include "check.hpp"

#include <functional>
#include <source_location>
#include <utility>

template <class Exception, class Fn>
Exception
check_throws(Fn&& action,
             std::source_location where = std::source_location::current())
{
  try {
    std::invoke(std::forward<Fn>(action));
  }
  catch (const Exception& error) {
    return error;
  }
  fail_check(where);
}

#endif // RYX_TESTS_CHECK_THROWS_HPP
