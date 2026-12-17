#ifndef RYX_TESTS_CHECK_HPP
#define RYX_TESTS_CHECK_HPP

#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <variant>

[[noreturn]] inline void
fail_check(std::source_location where = std::source_location::current())
{
  std::fprintf(stderr, "%s:%u: check failed\n", where.file_name(),
               static_cast<unsigned>(where.line()));
  std::fflush(stderr);
  std::_Exit(EXIT_FAILURE);
}

inline void check(bool condition,
                  std::source_location where = std::source_location::current())
{
  if (!condition) {
    fail_check(where);
  }
}

template <class T, class... Options>
const T&
check_alternative(const std::variant<Options...>& value,
                  std::source_location where = std::source_location::current())
{
  const auto* alternative = std::get_if<T>(&value);
  if (alternative == nullptr) {
    fail_check(where);
  }
  return *alternative;
}

#endif // RYX_TESTS_CHECK_HPP
