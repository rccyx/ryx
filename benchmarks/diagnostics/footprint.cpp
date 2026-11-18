#include "driver.hpp"

#include <cstdio>
#include <cstdlib>

namespace {

constexpr int DEPTH = RYX_BENCH_DEPTH;
constexpr auto MODE = bench::Mode::RYX_BENCH_MODE;

constexpr auto WORKFLOW = [] {
#if defined(RYX_BENCH_MANUAL)
  return bench::manual_workflow<DEPTH, MODE>;
#elif defined(RYX_BENCH_RESULT)
  return bench::ryx_workflow<DEPTH, MODE, false, 0, true>;
#else
  return bench::ryx_workflow<DEPTH, MODE>;
#endif
}();

} // namespace

int main(int argc, char** argv)
{
  const auto seed = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 17ULL;
  const int fail = argc > 2 ? std::atoi(argv[2]) : -1;
  std::printf("%llu\n", static_cast<unsigned long long>(WORKFLOW(seed, fail)));
}
