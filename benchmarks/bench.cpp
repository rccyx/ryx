#include "allocations.hpp"
#include "driver.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <system_error>

namespace {

using bench::Mode;
using bench::Word;
using Function = Word (*)(Word, int);

struct Case
{
  const char* implementation;
  int stages;
  Mode mode;
  int fail;
  Function run;
  bool nested = false;
  int contexts = 0;
};

struct Options
{
  int iterations = 0;
  bool check_allocations = false;
};

constexpr std::array MODE_NAMES{"sync", "async_first", "async_middle",
                                "async_last", "async_all"};

#ifdef RYX_COUNT_ALLOCATIONS
std::size_t _allocation_bound(const Case& workload)
{
  if (workload.mode == Mode::sync) {
    return 0;
  }
  const int executed = workload.fail < 0 ? workload.stages : workload.fail + 1;
  // one driver and one executor, plus the actual asynchronous stages reached.
  std::size_t bound = 2;
  for (int i = 0; i < executed; ++i) {
    if (bench::is_async(workload.mode, {.stages = workload.stages, .index = i})) {
      ++bound;
    }
  }
  return bound;
}
#endif

#ifndef RYX_COUNT_ALLOCATIONS
Word _checksum(const Case& workload, Word iterations)
{
  Word sum = 0;
  for (Word i = 0; i < iterations; ++i) {
    sum += workload.run(17 + i, workload.fail);
  }
  return sum;
}
#endif

void _measure(const Case& workload, Options options)
{
  const auto [implementation, stages, mode, fail, execute, nested, contexts] =
      workload;
  const auto expected =
      fail < 0 ? Word{17} + static_cast<Word>(stages)
               : bench::failure_code(fail + 1, static_cast<std::size_t>(contexts));
#ifdef RYX_COUNT_ALLOCATIONS
  bench::start_allocations();
#endif
  const auto observed = execute(17, fail);
#ifdef RYX_COUNT_ALLOCATIONS
  const auto allocation = bench::stop_allocations();
#endif
  if (observed != expected) {
    std::fprintf(stderr, "%s/%d/%d: incorrect outcome\n", implementation, stages,
                 fail);
    std::abort();
  }
  const auto* mode_name = MODE_NAMES[static_cast<std::size_t>(mode)];
  std::printf("%s,%d,%s,%d,%d,%d,", implementation, stages, mode_name,
              static_cast<int>(nested), contexts, fail);
#ifdef RYX_COUNT_ALLOCATIONS
  std::printf("%zu,%zu,%zu\n", allocation.calls, allocation.bytes,
              allocation.peak);
  if (options.check_allocations && contexts == 0 &&
      allocation.calls > _allocation_bound(workload))
  {
    std::fprintf(stderr, "%s/%d/%d: allocation bound exceeded\n", mode_name,
                 stages, fail);
    std::abort();
  }
#else
  std::array<double, 5> samples{};
  const auto n = static_cast<Word>(options.iterations);
  const auto sum = n * expected + (fail < 0 ? n * (n - 1) / 2 : 0);
  if (_checksum(workload, 100) != 100 * expected + (fail < 0 ? 100 * 99 / 2 : 0)) {
    std::abort();
  }
  for (auto& sample : samples) {
    const auto start = std::chrono::steady_clock::now();
    const auto checksum = _checksum(workload, n);
    const auto end = std::chrono::steady_clock::now();
    if (checksum != sum) {
      std::abort();
    }
    sample = std::chrono::duration<double, std::nano>(end - start).count() /
             static_cast<double>(n);
  }
  std::ranges::sort(samples);
  std::printf("%.3f,%.3f,%.3f,%d\n", samples[2], samples.front(), samples.back(),
              options.iterations);
#endif
}

template <int N, Mode M> void _compare(Options options)
{
  constexpr std::array workflows{
      Case{.implementation = "manual",
           .stages = N,
           .mode = M,
           .fail = -1,
           .run = bench::manual_workflow<N, M>},
      Case{.implementation = "match",
           .stages = N,
           .mode = M,
           .fail = -1,
           .run = bench::ryx_workflow<N, M>},
      Case{.implementation = "result",
           .stages = N,
           .mode = M,
           .fail = -1,
           .run = bench::ryx_workflow<N, M, false, 0, true>},
  };
  constexpr std::array failures{-1, 0, N / 2, N - 1};
  constexpr std::size_t count = N == 1 ? 2 : failures.size();
  for (std::size_t i = 0; i < count; ++i) {
    for (auto workload : workflows) {
      workload.fail = failures[i];
      _measure(workload, options);
    }
    if constexpr (M == Mode::sync) {
      _measure({.implementation = "manual_unrolled",
                .stages = N,
                .mode = M,
                .fail = failures[i],
                .run = bench::manual_unrolled<N>},
               options);
    }
    else if constexpr (N == 8) {
      _measure({.implementation = "manual_unrolled",
                .stages = N,
                .mode = M,
                .fail = failures[i],
                .run = bench::manual_unrolled_workflow<M>},
               options);
    }
  }
}

template <Mode M> void _compare_depths(Options options)
{
  _compare<1, M>(options);
  _compare<4, M>(options);
  _compare<8, M>(options);
  _compare<16, M>(options);
}

template <Mode M> void _extras(Options options)
{
  for (const int fail : {-1, 0, 4, 7}) {
    _measure({.implementation = "match_msg",
              .stages = 8,
              .mode = M,
              .fail = fail,
              .run = bench::ryx_workflow<8, M, false, 0, false, true>},
             options);
    _measure({.implementation = "result_msg",
              .stages = 8,
              .mode = M,
              .fail = fail,
              .run = bench::ryx_workflow<8, M, false, 0, true, true>},
             options);
    _measure({.implementation = "match",
              .stages = 8,
              .mode = M,
              .fail = fail,
              .run = bench::ryx_workflow<8, M, true>,
              .nested = true},
             options);
    _measure({.implementation = "result",
              .stages = 8,
              .mode = M,
              .fail = fail,
              .run = bench::ryx_workflow<8, M, true, 0, true>,
              .nested = true},
             options);
    _measure({.implementation = "match",
              .stages = 8,
              .mode = M,
              .fail = fail,
              .run = bench::ryx_workflow<8, M, false, 1>,
              .contexts = 1},
             options);
    _measure({.implementation = "match",
              .stages = 8,
              .mode = M,
              .fail = fail,
              .run = bench::ryx_workflow<8, M, false, 3>,
              .contexts = 3},
             options);
  }
}

template <int N, Mode M> void _sizes()
{
  using Chain = decltype(bench::chain<N, M>(0, -1));
  using Outcome = typename Chain::Outcome;
  std::printf("%d,%s,%zu,%zu,%zu\n", N, MODE_NAMES[static_cast<std::size_t>(M)],
              sizeof(Chain), sizeof(Outcome), sizeof(ryx::task<Outcome>));
}

void _print_sizes()
{
  using Task = ryx::task<bench::Expected>;
  std::printf(
      "type,bytes\nexpected,%zu\nresult,%zu\nfailure,%zu\ntask,%zu\n"
      "promise,%zu\n",
      sizeof(bench::Expected), sizeof(ryx::Result<Word, int>),
      sizeof(ryx::Failure<"Sizing", int>), sizeof(Task),
      sizeof(Task::promise_type));
  std::puts("stages,mode,chain_bytes,outcome_bytes,task_bytes");
  _sizes<1, Mode::sync>();
  _sizes<4, Mode::sync>();
  _sizes<8, Mode::sync>();
  _sizes<16, Mode::sync>();
  _sizes<32, Mode::sync>();
  _sizes<64, Mode::sync>();
  _sizes<8, Mode::first>();
  _sizes<8, Mode::all>();
  const auto empty =
      ryx::run<"Empty0">([] {
        return bench::Expected{1};
      }).next<"Empty1">([](Word x) {
          return bench::Expected{x};
        }).next<"Empty2">([](Word x) { return bench::Expected{x}; });
  std::printf("stateless_3_chain,%zu\n", sizeof(empty));
}

} // namespace

int main(int argc, char** argv)
{
  const std::string_view arg = argc > 1 ? argv[1] : "";
  if (arg == "--sizes") {
    _print_sizes();
    return 0;
  }

  Options options{.iterations = 100'000};
#ifdef RYX_COUNT_ALLOCATIONS
  options.check_allocations = arg == "--check";
  std::puts(
      "implementation,stages,mode,nested,contexts,fail,allocations,"
      "requested_bytes,peak_live_bytes");
#else
  if (!arg.empty()) {
    const auto* end = arg.data() + arg.size();
    const auto parsed = std::from_chars(arg.data(), end, options.iterations);
    if (parsed.ec != std::errc{} || parsed.ptr != end || options.iterations < 1 ||
        options.iterations > 10'000'000)
    {
      std::fprintf(stderr, "usage: %s [iterations in 1..10000000 | --sizes]\n",
                   argv[0]);
      return 2;
    }
  }
  std::puts(
      "implementation,stages,mode,nested,contexts,fail,median_ns,min_ns,"
      "max_ns,iterations");
#endif
  _compare_depths<Mode::sync>(options);
  _compare_depths<Mode::first>(options);
  _compare<8, Mode::middle>(options);
  _compare<8, Mode::last>(options);
  _compare<8, Mode::all>(options);
  _extras<Mode::sync>(options);
  _extras<Mode::first>(options);
  _extras<Mode::middle>(options);
  _extras<Mode::last>(options);
  _extras<Mode::all>(options);
}
