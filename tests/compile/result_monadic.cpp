#include "ryx/result.hpp"

#include <expected>

int main()
{
  ryx::Result<int, int> result = ryx::ok(42);

#if defined(AND_THEN_ERROR)
  auto rejected =
      result.and_then([](int value) -> std::expected<int, bool> { return value; });
#elif defined(OR_ELSE_VALUE)
  auto rejected = result.or_else(
      [](int cause) -> ryx::Result<long, int> { return ryx::ok(long(cause)); });
#elif defined(AND_THEN_RAW)
  auto rejected = result.and_then([](int value) { return value; });
#elif defined(OR_ELSE_RAW)
  auto rejected = result.or_else([](int cause) { return cause; });
#elif defined(TRANSFORM_REFERENCE)
  auto rejected = result.transform([](int& value) -> int& { return value; });
#else
#  error "select a rejection case"
#endif

  (void)rejected;
}
