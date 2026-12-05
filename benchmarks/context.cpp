#include "ryx/ryx.hpp"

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
#include <string>
#include <tuple>
#include <utility>

namespace {

using Clock = std::chrono::steady_clock;
using Value = std::uint64_t;
using Operation = Value (*)(Value, bool);

std::expected<Value, Value> _step(Value input, bool fail)
{
  if (fail) {
    return std::unexpected(input);
  }
  return input;
}

// Accept the previous vector representation as well, for text-only comparisons.
template <std::size_t I, class Context> decltype(auto) _field(const Context& context)
{
  if constexpr (requires { std::get<I>(context); }) {
    return std::get<I>(context);
  }
  else {
    return context[I];
  }
}

template <class Context> void _check_size(const Context& context, std::size_t size)
{
  if constexpr (requires { std::tuple_size<Context>::value; }) {
    if (std::tuple_size_v<Context> != size) {
      std::abort();
    }
  }
  else if (context.size() != size) {
    std::abort();
  }
}

[[gnu::noinline]] Value _plain(Value input, bool fail)
{
  return ryx::run<"Failed">([=] { return _step(input, fail); })
      .match([](Value value) { return value; }, ryx::on<"Failed">([](auto& error) {
               _check_size(error.ctx, 0);
               return error.cause + 1;
             }));
}

[[gnu::noinline]] Value _text(Value input, bool fail)
{
  return ryx::run<"Failed">([=] { return _step(input, fail); })
      .ctx("request")
      .match([](Value value) { return value; }, ryx::on<"Failed">([](auto& error) {
               _check_size(error.ctx, 1);
               if (_field<0>(error.ctx) != "request") {
                 std::abort();
               }
               return error.cause + 1;
             }));
}

constexpr char LONG_MESSAGE[] =
    "reading market data from the primary multicast gateway";

[[gnu::noinline]] Value _long_text(Value input, bool fail)
{
  return ryx::run<"Failed">([=] { return _step(input, fail); })
      .ctx(LONG_MESSAGE)
      .match([](Value value) { return value; }, ryx::on<"Failed">([](auto& error) {
               _check_size(error.ctx, 1);
               if (_field<0>(error.ctx) != LONG_MESSAGE) {
                 std::abort();
               }
               return error.cause + 1;
             }));
}

[[gnu::noinline]] Value _nested_plain(Value input, bool fail)
{
  return ryx::run<"Prepare">([=] { return _step(input, false); })
      .next([=](Value value) {
        return ryx::run<"Failed">([=] { return _step(value, fail); });
      })
      .match([](Value value) { return value; },
             ryx::on<"Prepare">([](auto&) -> Value { std::abort(); }),
             ryx::on<"Failed">([](auto& error) {
               _check_size(error.ctx, 0);
               return error.cause + 1;
             }));
}

[[gnu::noinline]] Value _nested_text(Value input, bool fail)
{
  return ryx::run<"Prepare">([=] { return _step(input, false); })
      .next([=](Value value) {
        return ryx::run<"Failed">([=] { return _step(value, fail); })
            .ctx("database");
      })
      .ctx("request")
      .ctx("query")
      .match([](Value value) { return value; },
             ryx::on<"Prepare">([](auto&) -> Value { std::abort(); }),
             ryx::on<"Failed">([](auto& error) {
               _check_size(error.ctx, 3);
               if (_field<0>(error.ctx) != "request" ||
                   _field<1>(error.ctx) != "query" ||
                   _field<2>(error.ctx) != "database") {
                 std::abort();
               }
               return error.cause + 1;
             }));
}

#ifndef RYX_BENCH_TEXT_ONLY
struct Metadata
{
  Value id;
};

struct Retry
{
  unsigned attempt;
};

[[gnu::noinline]] Value _mixed(Value input, bool fail)
{
  return ryx::run<"Prepare">([=] { return _step(input, false); })
      .next([=](Value value) {
        return ryx::run<"Failed">([=] { return _step(value, fail); })
            .ctx(Retry{2});
      })
      .ctx(Metadata{input})
      .ctx("query")
      .match([](Value value) { return value; },
             ryx::on<"Prepare">([](auto&) -> Value { std::abort(); }),
             ryx::on<"Failed">([](auto& error) {
               _check_size(error.ctx, 3);
               if (std::get<0>(error.ctx).id != error.cause ||
                   std::get<1>(error.ctx) != "query" ||
                   std::get<2>(error.ctx).attempt != 2) {
                 std::abort();
               }
               return error.cause + 1;
             }));
}
#endif

struct Case
{
  const char* label;
  Operation run;
};

constexpr std::array CASES{
    Case{"No context", _plain},
    Case{"One short string", _text},
    Case{"One long literal", _long_text},
    Case{"Nested no context", _nested_plain},
    Case{"Three nested strings", _nested_text},
#ifndef RYX_BENCH_TEXT_ONLY
    Case{"Nested mixed types", _mixed},
#endif
};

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
  if (sum != iterations * (iterations - 1) / 2 + (fail ? iterations : 0)) {
    std::abort();
  }
  return {std::chrono::duration<double, std::nano>(end - start).count() /
              static_cast<double>(iterations),
          static_cast<double>(allocations.calls) / static_cast<double>(iterations),
          static_cast<double>(allocations.bytes) / static_cast<double>(iterations)};
}

} // namespace

int main(int argc, char** argv)
{
  const Value iterations = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 500000;
  if (iterations == 0 || iterations > 1000000000) {
    return 1;
  }
#ifdef RYX_BENCH_ALLOCATIONS
  std::puts("Context construction and propagation (allocation instrumentation)");
  std::printf("%-24s%-10s%12s%12s\n", "Context", "Outcome", "Calls/op", "Bytes/op");
#else
  std::puts("Context construction and propagation (median of five batches)");
  std::printf("%-24s%-10s%12s\n", "Context", "Outcome", "ns/op");
#endif
  for (const auto& scenario : CASES) {
    for (const bool fail : {false, true}) {
      (void)_measure(scenario.run, fail, 1000);
      std::array<Sample, 5> samples{};
      for (auto& sample : samples) {
        sample = _measure(scenario.run, fail, iterations);
      }
      std::ranges::sort(samples, {}, &Sample::ns);
      const auto median = samples[samples.size() / 2];
      std::printf("%-24s%-10s", scenario.label, fail ? "failure" : "success");
#ifdef RYX_BENCH_ALLOCATIONS
      std::printf("%12.2f%12.2f\n", median.calls, median.bytes);
#else
      std::printf("%12.2f\n", median.ns);
#endif
    }
  }
}
