#include <ryx/ryx.hpp>

#include <array>
#include <thread>

int main()
{
  std::array<int, 4> results{};
  {
    std::array<std::jthread, 4> workers;
    for (unsigned i = 0; i < workers.size(); ++i) {
      workers[i] = std::jthread([&results, i] {
        for (int n = 0; n < 1000; ++n) {
          const ryx::Result result = ryx::run<"first">([]() -> ryx::Result<int, int> {
            return ryx::ok(41);
          }).next<"second">([](int v) -> ryx::Result<int, int> {
            return ryx::ok(v + 1);
          });
          if (!result || *result != 42) {
            return;
          }
        }
        results[i] = 42;
      });
    }
  }
  for (int value : results) {
    if (value != 42) {
      return 1;
    }
  }
  return 0;
}
