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
#include <vector>

namespace {

using namespace bench::trading;
using Clock = std::chrono::steady_clock;
using Workflow = Outcome (*)(Request);

enum class Case
{
  accepted,
  no_signal,
  malformed,
  risk_rejected
};

struct Scenario
{
  const char* name;
  Case kind;
};

struct Implementation
{
  const char* name;
  Workflow run;
};

constexpr std::array SCENARIOS{
    Scenario{"order accepted", Case::accepted},
    Scenario{"no signal", Case::no_signal},
    Scenario{"malformed packet", Case::malformed},
    Scenario{"risk rejected", Case::risk_rejected},
};

constexpr std::array IMPLEMENTATIONS{
    Implementation{"Manual", manual},
    Implementation{"RYX match", match},
    Implementation{"RYX result", materialized},
};

constexpr Limits LIMITS{
    .symbol = 7,
    .buy_limit = 125,
    .desired_quantity = 10,
    .max_quantity = 20,
    .max_notional = 2000,
};

struct Feed
{
  std::vector<Packet> packets;
  std::size_t packet_size = Packet{}.size();
  Limits limits = LIMITS;
  Quote final_quote{};
  std::uint64_t checksum = 0;
};

struct Observation
{
  Book book;
  std::uint64_t checksum;
};

std::uint64_t _fingerprint(const Outcome& outcome)
{
  if (!outcome) {
    return (std::uint64_t{1} << 48) + static_cast<std::uint64_t>(outcome.error());
  }
  if (!*outcome) {
    return 0;
  }
  const auto& order = **outcome;
  return std::uint64_t{order.sequence} * 100'000 +
         std::uint64_t{order.symbol} * 1000 + order.price * 31 + order.quantity;
}

Feed _feed(const Scenario& scenario, std::size_t count)
{
  Feed feed;
  feed.packets.reserve(count);
  if (scenario.kind == Case::malformed) {
    feed.packet_size -= 1;
  }
  if (scenario.kind == Case::risk_rejected) {
    feed.limits.max_quantity = 5;
  }

  for (std::size_t i = 0; i < count; ++i) {
    const auto offset = static_cast<std::uint32_t>(i % 13);
    const auto ask = (scenario.kind == Case::no_signal ? 130U : 101U) + offset;
    const auto ask_size = 8U + static_cast<std::uint32_t>(i % 5);
    const Quote quote{
        .sequence = static_cast<std::uint32_t>(i + 1),
        .symbol = 7,
        .bid = ask - 1,
        .ask = ask,
        .bid_size = 20,
        .ask_size = ask_size,
    };
    feed.packets.push_back(encode(quote));

    switch (scenario.kind) {
      case Case::accepted:
        feed.checksum += _fingerprint(Decision{Order{
            quote.sequence, 7, ask, std::min(ask_size, 10U)}});
        break;
      case Case::no_signal:
        break;
      case Case::malformed:
        feed.checksum += _fingerprint(std::unexpected(TradeError::malformed_packet));
        break;
      case Case::risk_rejected:
        feed.checksum += _fingerprint(std::unexpected(TradeError::risk_limit));
        break;
    }
    if (scenario.kind != Case::malformed) {
      feed.final_quote = quote;
    }
  }
  return feed;
}

void _verify(const Observation& observed, const Feed& feed)
{
  if (observed.checksum != feed.checksum || observed.book.top != feed.final_quote) {
    std::fputs("trading outcome checksum or final book differs\n", stderr);
    std::abort();
  }
}

struct Probe
{
  Quote quote;
  Quote initial_quote;
  Limits limits;
  std::size_t packet_size;
  Outcome expected;
  Quote final_quote;
};

void _probe(Workflow workflow, const Probe& probe)
{
  const auto packet = encode(probe.quote);
  Book book{probe.initial_quote};
  const auto outcome = workflow(
      {std::span(packet).first(probe.packet_size), book, probe.limits});
  if (outcome != probe.expected || book.top != probe.final_quote) {
    std::fputs("trading probe returned an incorrect outcome or book state\n", stderr);
    std::abort();
  }
}

void _check(Workflow workflow)
{
  constexpr Quote valid{1, 7, 100, 101, 20, 8};
  constexpr Quote expensive{1, 7, 129, 130, 20, 8};
  constexpr Quote crossed{1, 7, 101, 101, 20, 8};
  constexpr Quote wrong_symbol{1, 8, 100, 101, 20, 8};
  constexpr Limits tight{7, 125, 10, 5, 2000};
  constexpr Limits low_notional{7, 125, 10, 20, 500};

  constexpr std::array probes{
      Probe{valid, {}, LIMITS, 24, Decision{Order{1, 7, 101, 8}}, valid},
      Probe{expensive, {}, LIMITS, 24, Decision{}, expensive},
      Probe{valid, {}, LIMITS, 23,
            std::unexpected(TradeError::malformed_packet), {}},
      Probe{wrong_symbol, {}, LIMITS, 24,
            std::unexpected(TradeError::invalid_instrument), {}},
      Probe{crossed, {}, LIMITS, 24, std::unexpected(TradeError::invalid_quote),
            {}},
      Probe{valid, valid, LIMITS, 24, std::unexpected(TradeError::stale_sequence),
            valid},
      Probe{valid, {}, tight, 24, std::unexpected(TradeError::risk_limit), valid},
      Probe{valid, {}, low_notional, 24, std::unexpected(TradeError::risk_limit),
            valid},
  };
  for (const auto& probe : probes) {
    _probe(workflow, probe);
  }
}

Observation _execute(Workflow workflow, const Feed& feed)
{
  Observation observed{};
  for (const auto& packet : feed.packets) {
    const auto outcome = workflow(
        {std::span(packet).first(feed.packet_size), observed.book, feed.limits});
    observed.checksum += _fingerprint(outcome);
  }
  return observed;
}

#ifdef RYX_BENCH_ALLOCATIONS

void _measure(const Scenario& scenario, const Feed& feed)
{
  for (std::size_t i = 0; i < IMPLEMENTATIONS.size(); ++i) {
    const auto& impl = IMPLEMENTATIONS[i];
    bench::start_allocations();
    const auto observed = _execute(impl.run, feed);
    const auto allocation = bench::stop_allocations();
    _verify(observed, feed);
    const auto count = static_cast<double>(feed.packets.size());
    std::printf("%-19s%-15s%12.2f%15.2f\n", scenario.name, impl.name,
                static_cast<double>(allocation.calls) / count,
                static_cast<double>(allocation.bytes) / count);
#ifdef RYX_BENCH_AUDIT
    std::printf("RYX_ALLOC,Trading,%s,%zu,%zu,%zu,%zu\n", scenario.name, i,
                allocation.calls, allocation.bytes, feed.packets.size());
#endif
  }
}

#else

double _batch(Workflow workflow, const Feed& feed)
{
  const auto start = Clock::now();
  const auto observed = _execute(workflow, feed);
  const auto end = Clock::now();
  _verify(observed, feed);
  return std::chrono::duration<double, std::nano>(end - start).count() /
         static_cast<double>(feed.packets.size());
}

double _percentile(const std::vector<double>& samples, std::size_t permille)
{
  const auto rank = (samples.size() * permille + 999) / 1000;
  return samples[rank - 1];
}

void _tails(const Scenario& scenario, const Feed& feed)
{
  std::vector<double> samples(feed.packets.size());
  std::printf("\nIndividual events (ns, includes clock reads)\n");
  std::printf("%-19s%-15s%12s%12s%12s%12s\n", "Scenario", "Implementation",
              "p50", "p99", "p99.9", "max");

  for (const auto& impl : IMPLEMENTATIONS) {
    Observation observed{};
    for (std::size_t i = 0; i < feed.packets.size(); ++i) {
      const Request request{std::span(feed.packets[i]).first(feed.packet_size),
                            observed.book, feed.limits};
      const auto start = Clock::now();
      const auto outcome = impl.run(request);
      const auto end = Clock::now();
      samples[i] = std::chrono::duration<double, std::nano>(end - start).count();
      observed.checksum += _fingerprint(outcome);
    }
    _verify(observed, feed);
    std::ranges::sort(samples);
    std::printf("%-19s%-15s%12.2f%12.2f%12.2f%12.2f\n", scenario.name, impl.name,
                _percentile(samples, 500), _percentile(samples, 990),
                _percentile(samples, 999), samples.back());
  }
}

void _measure(const Scenario& scenario, const Feed& feed)
{
  std::array<std::array<double, 5>, IMPLEMENTATIONS.size()> samples{};

  for (const auto& impl : IMPLEMENTATIONS) {
    _batch(impl.run, feed);
  }
  for (std::size_t round = 0; round < samples[0].size(); ++round) {
    for (std::size_t i = 0; i < IMPLEMENTATIONS.size(); ++i) {
      const auto index = (round + i) % IMPLEMENTATIONS.size();
      samples[index][round] = _batch(IMPLEMENTATIONS[index].run, feed);
    }
  }
#ifdef RYX_BENCH_AUDIT
  for (std::size_t round = 0; round < samples[0].size(); ++round) {
    std::printf("RYX_SAMPLE,Trading,%s,%.9f,%.9f,%.9f\n", scenario.name,
                samples[0][round], samples[1][round], samples[2][round]);
  }
#endif
  for (auto& values : samples) {
    std::ranges::sort(values);
  }

  std::printf("\nBatch timing (median of 5 samples)\n");
  std::printf("%-19s%-15s%12s%12s%12s%15s\n", "Scenario", "Implementation",
              "ns/event", "Delta ns", "Delta %", "Events/sec");
  const auto baseline = samples[0][2];
  for (std::size_t i = 0; i < IMPLEMENTATIONS.size(); ++i) {
    const auto ns = samples[i][2];
    std::printf("%-19s%-15s%12.2f%+12.2f%+11.2f%%%15.0f\n", scenario.name,
                IMPLEMENTATIONS[i].name, ns, ns - baseline,
                (ns - baseline) / baseline * 100.0, 1e9 / ns);
  }
  _tails(scenario, feed);
}

#endif

std::size_t _iterations(std::string_view text)
{
  std::size_t count = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, count);
  if (parsed.ec != std::errc{} || parsed.ptr != end || count == 0 ||
      count > 10'000'000) {
    return 0;
  }
  return count;
}

} // namespace

int main(int argc, char** argv)
{
  const auto iterations = argc == 2 ? _iterations(argv[1]) : 500'000;
  if (argc > 2 || iterations == 0) {
    std::fputs("usage: ryx-trading [iterations: 1..10000000]\n", stderr);
    return 2;
  }

  for (const auto& impl : IMPLEMENTATIONS) {
    _check(impl.run);
  }

#ifdef RYX_BENCH_ALLOCATIONS
  std::puts("\nTrading heap allocations and requested bytes per event");
  std::printf("%-19s%-15s%12s%15s\n", "Scenario", "Implementation", "Calls",
              "Bytes");
#else
  std::printf("\nTrading: %zu events per sample\n", iterations);
#endif
  for (const auto& scenario : SCENARIOS) {
    const auto feed = _feed(scenario, iterations);
    _measure(scenario, feed);
  }
}
