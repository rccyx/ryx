#ifndef RYX_BENCH_TIMING_HPP
#define RYX_BENCH_TIMING_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>

namespace bench {

inline constexpr std::size_t SAMPLES = 5;

using Samples = std::array<double, SAMPLES>;

inline double median(Samples values)
{
  std::ranges::sort(values);
  return values[values.size() / 2];
}

inline double paired_delta(const Samples& samples, const Samples& baseline)
{
  Samples differences{};
  for (std::size_t i = 0; i < SAMPLES; ++i) {
    differences[i] = samples[i] - baseline[i];
  }
  return median(differences);
}

inline void timing_header()
{
  std::printf("%-21s %-17s %10s %12s %12s %10s %10s %10s\n", "Scenario",
              "Implementation", "ns/op", "vs manual", "vs tagged",
              "Min batch", "Max batch", "Mops/s");
}

inline void timing_row(const char* scenario, const char* name,
                       const Samples& samples, const Samples& manual,
                       const Samples& tagged)
{
  const auto [minimum, maximum] = std::ranges::minmax(samples);
  std::printf("%-21s %-17s %10.2f %+12.2f %+12.2f %10.2f %10.2f %10.2f\n",
              scenario, name, median(samples), paired_delta(samples, manual),
              paired_delta(samples, tagged), minimum, maximum, 1000.0 / median(samples));
}

} // namespace bench

#endif
