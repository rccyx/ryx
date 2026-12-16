#include "ryx/ryx.hpp"
#include "start_awaiting.hpp"
#include "manual_event.hpp"
#include "timing.hpp"

#ifdef RYX_BENCH_ALLOCATIONS
#include "allocations.hpp"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <expected>
#include <optional>
#include <utility>

namespace {

using Value = std::uint64_t;
using Clock = std::chrono::steady_clock;

template <std::size_t N> struct Payload
{
  std::array<Value, N> words;
};

template <std::size_t N>
[[gnu::noinline]] ryx::task<std::expected<Payload<N>, Value>>
_fetch(Value input, bool fail)
{
  if (fail) {
    co_return std::unexpected(input);
  }
  Payload<N> result;
  result.words.fill(input);
  co_return result;
}

template <std::size_t N>
[[gnu::noinline]] ryx::task<std::expected<Payload<N>, Value>>
_fetch_suspended(Value input, bool fail, ManualEvent& event)
{
  co_await event;
  if (fail) {
    co_return std::unexpected(input);
  }
  Payload<N> result;
  result.words.fill(input);
  co_return result;
}

template <std::size_t N, bool Suspend>
auto _start_fetch(Value input, bool fail, ManualEvent& event)
{
  if constexpr (Suspend) {
    return _fetch_suspended<N>(input, fail, event);
  }
  else {
    return _fetch<N>(input, fail);
  }
}

template <std::size_t N, bool Suspend>
ryx::task<Value> _manual_terminal(Value input, bool fail, ManualEvent& event)
{
  const auto result = co_await _start_fetch<N, Suspend>(input, fail, event);
  if (!result) {
    co_return result.error() * 2 + 1;
  }
  co_return result->words.front() + result->words.back();
}

template <bool Suspend, class Pending>
Value _complete(Pending pending, ManualEvent& event)
{
  std::optional<Value> output;
  const auto driver = capture_awaited(std::move(pending), output);
  if constexpr (Suspend) {
    if (driver.done() || output || !event.has_waiter()) {
      std::abort();
    }
    event.signal();
  }
  if (!driver.done() || !output || event.has_waiter()) {
    std::abort();
  }
  return *output;
}

template <std::size_t N, bool Suspend>
[[gnu::noinline]] Value _manual(Value input, bool fail)
{
  ManualEvent event;
  return _complete<Suspend>(_manual_terminal<N, Suspend>(input, fail, event), event);
}

template <std::size_t N, bool Suspend>
[[gnu::noinline]] Value _run(Value input, bool fail)
{
  ManualEvent event;
  auto pending = ryx::run<"FetchFailed">([=, &event] {
                         return _start_fetch<N, Suspend>(input, fail, event);
                       })
                     .match(
                         [](const Payload<N>& payload) {
                           return payload.words.front() + payload.words.back();
                         },
                         ryx::on<"FetchFailed">([](const auto& fault) {
                           return fault.cause * 2 + 1;
                         }));
  return _complete<Suspend>(std::move(pending), event);
}

template <std::size_t N>
[[gnu::noinline]] std::expected<Payload<N>, Value>
_expand(const Payload<1>& input)
{
  Payload<N> result;
  result.words.fill(input.words.front());
  return result;
}

template <std::size_t N>
[[gnu::noinline]] std::expected<Value, Value> _reduce(const Payload<N>& payload)
{
  return payload.words.front() + payload.words.back();
}

template <std::size_t N>
ryx::task<Value> _manual_nested_terminal(Value input, bool fail,
                                         ManualEvent& event)
{
  const auto fetched = co_await _start_fetch<1, true>(input, fail, event);
  if (!fetched) {
    co_return fetched.error() * 2 + 1;
  }
  const auto expanded = _expand<N>(*fetched);
  if (!expanded) {
    co_return expanded.error() * 2 + 1;
  }
  const auto reduced = _reduce(*expanded);
  co_return reduced ? *reduced : reduced.error() * 2 + 1;
}

template <std::size_t N>
[[gnu::noinline]] Value _manual_nested(Value input, bool fail)
{
  ManualEvent event;
  return _complete<true>(_manual_nested_terminal<N>(input, fail, event), event);
}

template <std::size_t N>
[[gnu::noinline]] Value _nested(Value input, bool fail)
{
  ManualEvent event;
  const auto on_failure = [](const auto& fault) { return fault.cause * 2 + 1; };
  auto pending =
      ryx::run<"Prepare">([=] { return std::expected<Value, Value>(input); })
          .next([&](Value value) {
            return ryx::run<"Fetch">([=, &event] {
                     return _start_fetch<1, true>(value, fail, event);
                   }).template next<"Expand", _expand<N>>()
                       .template next<"Reduce", _reduce<N>>();
          })
          .match([](Value value) { return value; },
                 ryx::on<"Prepare">(on_failure), ryx::on<"Fetch">(on_failure),
                 ryx::on<"Expand">(on_failure), ryx::on<"Reduce">(on_failure));
  return _complete<true>(std::move(pending), event);
}

using Operation = Value (*)(Value, bool);

struct Case
{
  std::size_t bytes;
  const char* mode;
  std::array<Operation, 2> implementations;
};

constexpr std::array CASES{
    Case{sizeof(Payload<1>), "immediate", {_manual<1, false>, _run<1, false>}},
    Case{sizeof(Payload<16>), "immediate", {_manual<16, false>, _run<16, false>}},
    Case{sizeof(Payload<128>), "immediate", {_manual<128, false>, _run<128, false>}},
    Case{sizeof(Payload<1>), "suspended", {_manual<1, true>, _run<1, true>}},
    Case{sizeof(Payload<16>), "suspended", {_manual<16, true>, _run<16, true>}},
    Case{sizeof(Payload<128>), "suspended", {_manual<128, true>, _run<128, true>}},
    Case{sizeof(Payload<128>), "nested suffix",
         {_manual_nested<128>, _nested<128>}},
};

constexpr std::array NAMES{"Manual", "ryx match"};

struct Sample
{
  double ns;
  double calls;
  double bytes;
};

Sample _measure(Operation run, bool fail, Value iterations)
{
  Value sum = 0;
#ifdef RYX_BENCH_ALLOCATIONS
  bench::start_allocations();
#endif
  const auto start = Clock::now();
  for (Value i = 0; i < iterations; ++i) {
    sum += run(i, fail);
  }
  const auto end = Clock::now();
#ifdef RYX_BENCH_ALLOCATIONS
  const auto allocations = bench::stop_allocations();
#else
  constexpr struct
  {
    std::size_t calls = 0;
    std::size_t bytes = 0;
  } allocations{};
#endif
  if (sum != iterations * (iterations - 1) + (fail ? iterations : 0)) {
    std::abort();
  }
  const auto count = static_cast<double>(iterations);
  return {std::chrono::duration<double, std::nano>(end - start).count() / count,
          static_cast<double>(allocations.calls) / count,
          static_cast<double>(allocations.bytes) / count};
}

} // namespace

int main(int argc, char** argv)
{
  const Value iterations = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 200000;
  if (iterations == 0 || iterations > 1000000000) {
    return 1;
  }
#ifdef RYX_BENCH_ALLOCATIONS
  std::printf("%10s %-12s %-10s %-14s %12s %12s\n", "Payload B", "Mode",
              "Outcome", "Implementation", "Calls/op", "Bytes/op");
#else
  std::printf("%10s %-12s %-10s %-14s %12s %12s\n", "Payload B", "Mode",
              "Outcome", "Implementation", "ns/op", "vs manual");
#endif
  for (const auto& scenario : CASES) {
    for (const bool fail : {false, true}) {
      for (const auto run : scenario.implementations) {
        (void)_measure(run, fail, 1000);
      }
#ifdef RYX_BENCH_ALLOCATIONS
      for (std::size_t i = 0; i < NAMES.size(); ++i) {
        const auto sample = _measure(scenario.implementations[i], fail, iterations);
        std::printf("%10zu %-12s %-10s %-14s %12.2f %12.2f\n", scenario.bytes,
                    scenario.mode, fail ? "failure" : "success", NAMES[i],
                    sample.calls, sample.bytes);
      }
#else
      std::array<bench::Samples, NAMES.size()> samples{};
      for (std::size_t round = 0; round < bench::SAMPLES; ++round) {
        for (std::size_t i = 0; i < NAMES.size(); ++i) {
          const auto index = (round + i) % NAMES.size();
          samples[index][round] = _measure(scenario.implementations[index], fail, iterations).ns;
        }
      }
      for (std::size_t i = 0; i < NAMES.size(); ++i) {
        std::printf("%10zu %-12s %-10s %-14s %12.2f %+12.2f\n", scenario.bytes,
                    scenario.mode, fail ? "failure" : "success", NAMES[i],
                    bench::median(samples[i]), bench::paired_delta(samples[i], samples.front()));
      }
#endif
    }
  }
}
