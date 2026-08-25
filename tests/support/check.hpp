#ifndef RYX_TESTS_CHECK_HPP
#define RYX_TESTS_CHECK_HPP

#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <variant>

inline void check(bool condition,
                  std::source_location where = std::source_location::current())
{
  if (!condition) {
    std::fprintf(stderr, "%s:%u: check failed\n", where.file_name(),
                 static_cast<unsigned>(where.line()));
    std::abort();
  }
}

template <class T, class... Options>
const T&
check_alternative(const std::variant<Options...>& value,
                  std::source_location where = std::source_location::current())
{
  const auto* alternative = std::get_if<T>(&value);
  check(alternative != nullptr, where);
  return *alternative;
}

#endif // RYX_TESTS_CHECK_HPP
