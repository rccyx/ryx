#include "driver.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv)
{
  const int iterations = argc > 1 ? std::atoi(argv[1]) : 1'000'000;
  for (int sample = 0; sample < 5; ++sample) {
    for (auto fn : {bench::manual_workflow<8, bench::Mode::sync>,
                    bench::manual_unrolled<8>,
                    bench::ryx_workflow<8, bench::Mode::sync>})
    {
      bench::Word sum = 0;
      const auto start = std::chrono::steady_clock::now();
      for (int i = 0; i < iterations; ++i) {
        sum += fn(static_cast<bench::Word>(i) + 17, -1);
      }
      const auto end = std::chrono::steady_clock::now();
      std::printf("%.3f %llu\n",
                  std::chrono::duration<double, std::nano>(end - start).count() /
                      static_cast<double>(iterations),
                  static_cast<unsigned long long>(sum));
    }
  }
}
