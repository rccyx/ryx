#include <ryx/ryx.hpp>

int value()
{
  const ryx::Result result = ryx::run<"first">([]() -> ryx::Result<int, int> {
    return ryx::ok(40);
  }).next<"second">([](int n) -> ryx::Result<int, int> {
    return ryx::ok(n + 1);
  });
  return result ? *result : 0;
}
