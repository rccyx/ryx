#include <ryx/ryx.hpp>

int value();

int main()
{
  ryx::Result<int, int> result = ryx::ok(value() + 1);
  return result && *result == 42 ? 0 : 1;
}
