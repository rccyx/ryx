#include "workflow.hpp"

#ifdef RYX_BENCH_ALLOCATIONS
#include "allocations.hpp"
#endif

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <system_error>

namespace {

using bench::OrderError;
using bench::Receipt;
using bench::Request;
using Workflow = Receipt (*)(Request);

struct Sample
{
  Request request;
  Receipt expected;
};

struct Scenario
{
  const char* name;
  std::array<Sample, 4> orders;
};

struct Group
{
  const char* name;
  std::array<Workflow, 3> workflows;
};

constexpr std::array SCENARIOS{
    Scenario{
        .name = "success",
        .orders = {
            Sample{{"2", "1250", 5000}, 2500},
            Sample{{"10", "199", 2000}, 1891},
            Sample{{"25", "400", 10000}, 9500},
            Sample{{"3", "799", 3000}, 2397},
        },
    },
    Scenario{
        .name = "parse failure",
        .orders = {
            Sample{{"two", "1250", 5000},
                   std::unexpected(OrderError::invalid_quantity)},
            Sample{{"10", "19x", 2000}, std::unexpected(OrderError::invalid_price)},
            Sample{{"", "400", 10000},
                   std::unexpected(OrderError::invalid_quantity)},
            Sample{{"3", "-799", 3000}, std::unexpected(OrderError::invalid_price)},
        },
    },
    Scenario{
        .name = "credit rejected",
        .orders = {
            Sample{{"2", "1250", 2000},
                   std::unexpected(OrderError::insufficient_credit)},
            Sample{{"10", "199", 1800},
                   std::unexpected(OrderError::insufficient_credit)},
            Sample{{"25", "400", 9000},
                   std::unexpected(OrderError::insufficient_credit)},
            Sample{{"3", "799", 2000},
                   std::unexpected(OrderError::insufficient_credit)},
        },
    },
};

constexpr std::array GROUPS{
    Group{"Synchronous", {bench::manual, bench::match, bench::materialized}},
    Group{"Asynchronous", {bench::manual_async, bench::match_async,
                           bench::materialized_async}},
};

constexpr std::array EXTRA_CHECKS{
    Sample{{"0", "100", 1000}, std::unexpected(OrderError::quantity_out_of_range)},
    Sample{{"1001", "100", 1000},
           std::unexpected(OrderError::quantity_out_of_range)},
    Sample{{"2", "0", 1000}, std::unexpected(OrderError::zero_price)},
    Sample{{"2", "4294967295", 0}, std::unexpected(OrderError::amount_overflow)},
};

constexpr std::size_t DEFAULT_ITERATIONS = 500'000;
constexpr std::size_t MAX_ITERATIONS = 10'000'000;

void _verify(Workflow workflow, const Sample& sample)
{
  if (workflow(sample.request) != sample.expected) {
    std::fputs("order outcome differs from expected value or cause\n", stderr);
    std::abort();
  }
}

void _verify_scenario(const Group& group, const Scenario& scenario)
{
  for (const auto workflow : group.workflows) {
    for (const auto& sample : scenario.orders) {
      _verify(workflow, sample);
    }
  }
}

#ifdef RYX_BENCH_ALLOCATIONS

void _measure(const Scenario& scenario, const Group& group)
{
  std::printf("%-18s", scenario.name);
#ifdef RYX_BENCH_AUDIT
  std::array<bench::Allocations, 3> allocated{};
#endif
  for (std::size_t i = 0; i < group.workflows.size(); ++i) {
    const auto workflow = group.workflows[i];
    bench::start_allocations();
    for (const auto& sample : scenario.orders) {
      _verify(workflow, sample);
    }
    const auto counts = bench::stop_allocations();
#ifdef RYX_BENCH_AUDIT
    allocated[i] = counts;
#endif
    const auto orders = static_cast<double>(scenario.orders.size());
    std::printf("%10.1f / %-8.1f", static_cast<double>(counts.calls) / orders,
                static_cast<double>(counts.bytes) / orders);
  }
  std::puts("");
#ifdef RYX_BENCH_AUDIT
  for (std::size_t i = 0; i < allocated.size(); ++i) {
    std::printf("RYX_ALLOC,%s,%s,%zu,%zu,%zu,%zu\n", group.name, scenario.name,
                i, allocated[i].calls, allocated[i].bytes, scenario.orders.size());
  }
#endif
}

#else

std::uint64_t _fingerprint(const Receipt& receipt)
{
  if (receipt) {
    return *receipt;
  }
  return (std::uint64_t{1} << 32) + static_cast<std::uint64_t>(receipt.error());
}

std::uint64_t _expected_sum(const Scenario& scenario, std::size_t iterations)
{
  std::uint64_t sum = 0;
  for (std::size_t i = 0; i < scenario.orders.size(); ++i) {
    const auto repeats = iterations / scenario.orders.size() +
                         (i < iterations % scenario.orders.size() ? 1 : 0);
    sum += _fingerprint(scenario.orders[i].expected) * repeats;
  }
  return sum;
}

struct Timing
{
  const Scenario& scenario;
  std::size_t iterations;
  std::uint64_t expected_sum;
};

double _time(Workflow workflow, const Timing& timing)
{
  std::uint64_t sum = 0;
  const auto start = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < timing.iterations; ++i) {
    const auto& orders = timing.scenario.orders;
    sum += _fingerprint(workflow(orders[i % orders.size()].request));
  }
  const auto end = std::chrono::steady_clock::now();

  if (sum != timing.expected_sum) {
    std::fputs("benchmark checksum mismatch\n", stderr);
    std::abort();
  }
  return std::chrono::duration<double, std::nano>(end - start).count() /
         static_cast<double>(timing.iterations);
}

void _measure(const Group& group, const Timing& timing)
{
  const auto& scenario = timing.scenario;
  const Timing warmup{scenario, 1024, _expected_sum(scenario, 1024)};
  std::array<std::array<double, 5>, 3> samples{};

  for (const auto workflow : group.workflows) {
    _time(workflow, warmup);
  }

  // rotate the order to reduce bias from temperature and frequency changes.
  for (std::size_t round = 0; round < samples[0].size(); ++round) {
    for (std::size_t i = 0; i < group.workflows.size(); ++i) {
      const auto index = (round + i) % group.workflows.size();
      samples[index][round] = _time(group.workflows[index], timing);
    }
  }

#ifdef RYX_BENCH_AUDIT
  for (std::size_t round = 0; round < samples[0].size(); ++round) {
    std::printf("RYX_SAMPLE,%s,%s,%.9f,%.9f,%.9f\n", group.name, scenario.name,
                samples[0][round], samples[1][round], samples[2][round]);
  }
#endif
  std::printf("%-18s", scenario.name);
  for (auto& values : samples) {
    std::ranges::sort(values);
  }
  const auto manual = samples[0][2];
  std::printf("%12.2f", manual);
  for (std::size_t i = 1; i < samples.size(); ++i) {
    const auto measured = samples[i][2];
    const auto delta = measured - manual;
    std::printf("%12.2f%+10.2f%+9.1f%%", measured, delta,
                delta / manual * 100.0);
  }
  std::puts("");
}

std::size_t _iterations(std::string_view text)
{
  std::size_t count = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, count);
  if (parsed.ec != std::errc{} || parsed.ptr != end || count == 0 ||
      count > MAX_ITERATIONS) {
    return 0;
  }
  return count;
}

#endif

} // namespace

int main([[maybe_unused]] int argc, [[maybe_unused]] char** argv)
{
#ifdef RYX_BENCH_ALLOCATIONS
  std::puts("\nHeap allocations / requested bytes per order (mean)");
#else
  const auto iterations = argc == 2 ? _iterations(argv[1]) : DEFAULT_ITERATIONS;
  if (argc > 2 || iterations == 0) {
    std::fputs("usage: ryx-bench [iterations: 1..10000000]\n", stderr);
    return 2;
  }
  std::printf("Time per order (ns, median of 5 x %zu orders)\n", iterations);
#endif

  for (const auto& group : GROUPS) {
    for (const auto workflow : group.workflows) {
      for (const auto& sample : EXTRA_CHECKS) {
        _verify(workflow, sample);
      }
    }
    std::printf("\n%s\n", group.name);
#ifdef RYX_BENCH_ALLOCATIONS
    std::printf("%-18s%21s%21s%21s\n", "Scenario", "Manual", "RYX match",
                "RYX result");
#else
    std::printf("%-18s%12s%12s%10s%10s%12s%10s%10s\n", "Scenario",
                "Manual ns", "Match ns", "Delta ns", "Delta %", "Result ns",
                "Delta ns", "Delta %");
#endif
    for (const auto& scenario : SCENARIOS) {
      _verify_scenario(group, scenario);
#ifdef RYX_BENCH_ALLOCATIONS
      _measure(scenario, group);
#else
      _measure(group, Timing{scenario, iterations,
                             _expected_sum(scenario, iterations)});
#endif
    }
  }
}
