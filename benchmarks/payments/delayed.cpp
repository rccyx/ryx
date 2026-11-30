#include "workflow.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <expected>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using bench::DelayedRequest;
using bench::Receipt;
using Workflow = Receipt (*)(DelayedRequest);

constexpr std::array WORKFLOWS{
    bench::manual_delayed, bench::match_delayed, bench::materialized_delayed};
constexpr std::array DELAYS{0ms, 10ms, 100ms, 300ms, 500ms, 1000ms};
constexpr std::size_t SAMPLES = 3;

void _verify(const Receipt& observed, const Receipt& expected)
{
  if (observed != expected) {
    std::fputs("simulated payment returned an unexpected outcome\n", stderr);
    std::abort();
  }
}

double _time(Workflow workflow, const DelayedRequest& request)
{
  const auto start = Clock::now();
  const auto receipt = workflow(request);
  const auto end = Clock::now();
  _verify(receipt, Receipt{9500});
  return std::chrono::duration<double, std::milli>(end - start).count();
}

void _measure(std::chrono::milliseconds delay)
{
  const DelayedRequest request{{"25", "400", 10000}, delay};
  std::array<std::array<double, SAMPLES>, WORKFLOWS.size()> samples{};

  // alternate execution order so one implementation does not always run first.
  for (std::size_t round = 0; round < SAMPLES; ++round) {
    for (std::size_t i = 0; i < WORKFLOWS.size(); ++i) {
      const auto index = (round + i) % WORKFLOWS.size();
      samples[index][round] = _time(WORKFLOWS[index], request);
    }
  }
  for (auto& sample : samples) {
    std::ranges::sort(sample);
  }

  const auto manual = samples[0][SAMPLES / 2];
  std::printf("%8lld%14.6f", static_cast<long long>(delay.count()), manual);
  for (std::size_t i = 1; i < WORKFLOWS.size(); ++i) {
    const auto measured = samples[i][SAMPLES / 2];
    std::printf("%14.6f%+14.6f", measured, measured - manual);
  }
  std::puts("");
}

} // namespace

int main()
{
  for (const auto workflow : WORKFLOWS) {
    _verify(workflow({{"25", "400", 10000}, 0ms}), Receipt{9500});
    _verify(workflow({{"bad", "400", 10000}, 0ms}),
            std::unexpected(bench::OrderError::invalid_quantity));
    _verify(workflow({{"25", "400", 100}, 0ms}),
            std::unexpected(bench::OrderError::insufficient_credit));
  }

  std::puts("Simulated payment authorization (ms, median of 3 requests)");
  std::puts("Blocking sleep on the calling thread; no network or external service.");
  std::puts("Deltas include timer and wake-up jitter.");
  std::printf("%8s%14s%14s%14s%14s%14s\n", "Wait ms", "Manual ms",
              "Match ms", "Delta ms", "Result ms", "Delta ms");
  for (const auto delay : DELAYS) {
    _measure(delay);
  }
}
