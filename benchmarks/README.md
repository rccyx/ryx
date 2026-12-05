# ryx benchmarks

ryx is a header-only C++23 library for composing fallible operations with compile-time failure tags and automatic error propagation. The benchmarks compare ryx with manual `std::expected` checks in trading, payment processing, context and coroutine storage workloads.

## TL;DR

The following reference run was supplied by the maintainer on an Intel Core
i7-1255U with GCC 16.1.0, C++23, `-O3 -DNDEBUG -fno-exceptions -fno-rtti`,
without LTO. It uses the earlier five-batch reporting format with 500,000
operations per batch. The revised harness below adds mixed outcomes, paired
deltas, context and coroutine storage tracks.

| Successful workload | Manual | Native monadic | Manual tagged | ryx match | ryx result |
| --- | ---: | ---: | ---: | ---: | ---: |
| Trading | 21.68 ns | 21.99 ns | 24.76 ns | 25.04 ns | 27.10 ns |
| Synchronous payment | 27.36 ns | 32.72 ns | 27.19 ns | 30.50 ns | 31.58 ns |
| Asynchronous payment | 56.55 ns | 60.25 ns | 57.57 ns | 62.93 ns | 58.04 ns |

The trading match path adds 3.36 ns over manual checks and 0.28 ns over
the manual tagged implementation in this run. Both synchronous workloads
record zero heap allocations. Async payment allocation counts match manual
composition, with larger requested coroutine frames.

The workloads are single-threaded, in-memory synthetic workloads. The
accepted trading match path processes roughly 40 million events per second.
This does not measure an exchange connection or a complete trading system.
A few nanoseconds per pipeline also do not imply a proportional slowdown
in an application that spends milliseconds waiting for I/O.

Use `.match()` for immediate exhaustive handling and `ryx::Result` when
the caller needs the typed outcome. Measure both on your own target.

## What is measured?

Every comparison uses the same domain operations, input data and return type.

| Implementation | Execution |
| --- | --- |
| Manual | Check each `std::expected` and return early on failure. |
| ryx match | Execute a tagged runner using exhaustive match handlers. |
| ryx result | Materialize a typed result and inspect its value or failure variant. |
| Native monadic | Compose with C++23 `std::expected::and_then` (and explicit coroutine awaits where required). |
| Manual tagged | Handwrite early-return checks with the same tagged failure variant as ryx. |

The measured work includes construction, execution, outcome handling and destruction. The runners use compile-time tags without optional messages or diagnostic context.

The revised timing tables report paired absolute differences against both manual checks and manual tagged checks.

## Trading

The benchmark simulates processing binary market quotes for one instrument, updating its order book and deciding whether to place a buy order.

```cpp
Quote quote{
    .sequence = 1,
    .symbol = 7,
    .bid = 100,
    .ask = 101,
    .bid_size = 20,
    .ask_size = 8,
};

Packet packet = encode(quote);
```

A quote occupies 24 bytes on the wire. The bid and ask are the current buying and selling prices, expressed in integer ticks.

The strategy buys at an ask of at most 125 ticks, requesting up to 10 units subject to risk limits. This example produces an order for 8 units at 101 ticks.

| Operation | Work |
| --- | --- |
| `decode` | Decode the packet, rejecting incorrect lengths. |
| `validate` | Check the instrument, prices and quantities. |
| `update` | Reject stale sequences and update the top of the book. |
| `decide` | Evaluate the buying threshold and risk limits. |

An empty decision represents a successful evaluation without a trading signal. An unexpected error represents a failed operation.

```cpp
using Decision = std::optional<Order>;
using Outcome = std::expected<Decision, TradeError>;
```

See [market.cpp](trading/market.cpp) for the operations and [workflow.cpp](trading/workflow.cpp) for the implementations.

### Manual C++

```cpp
Outcome manual(Request request)
{
  const auto decoded = decode(request.packet);
  if (!decoded) {
    return std::unexpected(decoded.error());
  }

  const auto validated = validate(*decoded, request.limits);
  if (!validated) {
    return std::unexpected(validated.error());
  }

  const auto updated = update(request.book, *validated);
  if (!updated) {
    return std::unexpected(updated.error());
  }

  return decide(*updated, request.limits);
}
```

### ryx match

```cpp
auto _runner(Request request)
{
  return ryx::run<"DecodeFailed">([request] { return decode(request.packet); })
      .next<"ValidateFailed">([&limits = request.limits](Quote quote) {
        return validate(quote, limits);
      })
      .next<"UpdateFailed">([&book = request.book](Quote quote) {
        return update(book, quote);
      })
      .next<"RiskRejected">([&limits = request.limits](const Quote& quote) {
        return decide(quote, limits);
      });
}

Outcome match(Request request)
{
  const auto failure = [](const auto& fault) -> Outcome {
    return std::unexpected(fault.cause);
  };

  return _runner(request).match(
      [](const Decision& decision) -> Outcome { return decision; },
      ryx::on<"DecodeFailed">(failure),
      ryx::on<"ValidateFailed">(failure),
      ryx::on<"UpdateFailed">(failure),
      ryx::on<"RiskRejected">(failure));
}
```

### ryx result

```cpp
Outcome materialized(Request request)
{
  ryx::Result outcome = _runner(request);

  if (outcome) {
    return *outcome;
  }

  return std::visit(
      [](const auto& failure) -> Outcome {
        return std::unexpected(failure.cause);
      },
      outcome.error());
}
```

Both ryx implementations execute the same runner. A failure skips the remaining stages and retains the stage tag and original cause.

The terminal handlers return the original cause so all five implementations expose the same `Outcome`. Tag construction is exercised internally, but tags are not retained at the external boundary.

### Scenarios

| Scenario | Execution |
| --- | --- |
| Order accepted | Valid quote. Update the book and produce an order. |
| No signal | Ask above 125 ticks. Update the book without producing an order. |
| Malformed packet | Receive 23 bytes instead of 24. Stop at decoding. |
| Risk rejected | Update the book, then reject the order against the quantity limit. |
| Mixed feed | Deterministic pseudorandom feed: approximately 70% accepted, 20% no signal, 9% risk rejection and 1% invalid instrument. |

The input feed is generated before timing. Each sample starts with an empty book and retains its state between events. The benchmark checks the final book state and a checksum of the returned outcomes.

### Trading results

Maintainer reference run (ns/event, median of five 500,000-event batches):

| Scenario | Manual | ryx match | ryx result | Native monadic | Manual tagged |
| --- | ---: | ---: | ---: | ---: | ---: |
| Order accepted | 21.68 | 25.04 | 27.10 | 21.99 | 24.76 |
| No signal | 21.93 | 23.12 | 23.16 | 21.46 | 22.56 |
| Malformed packet | 5.88 | 7.17 | 7.30 | 5.89 | 7.28 |
| Risk rejected | 18.63 | 20.71 | 20.11 | 18.69 | 19.92 |

All paths recorded zero heap allocations. The mixed feed was added after
this run; run the revised benchmark to obtain its timings.

#### Individual-event latency

Use the separate `--tails` pass for p50, p99, p99.9 and maximum observed
latency. The old run reported accepted-event p99 values of 30 ns for
manual checks, 46 ns for ryx match, 42 ns for ryx result, 41 ns for native
monadic and 55 ns for manual tagged. These include clock reads and
scheduler interruptions. The revised harness reports an adjacent-clock-read
baseline alongside them. Do not subtract one percentile from another or
treat a single observed maximum as a hardware latency guarantee.

## Payments

The payment benchmark processes an order with a quantity, unit price and available credit.

```cpp
Request request{
    .quantity = "25",
    .price_cents = "400",
    .credit_cents = 10000,
};
```

The order contains 25 units at $4 each. Purchases of at least 10 units receive a 5% discount. The amount due is $95, covered by $100 of available credit.

| Operation | Work |
| --- | --- |
| `parse` | Convert quantity and price strings into integers. |
| `validate` | Check quantity and price limits. |
| `price` | Compute the discounted amount in cents and check overflow. |
| `authorize` | Return the amount if the credit covers it. |

The domain functions are in [order.cpp](payments/order.cpp).

### Manual C++

```cpp
std::expected<Quote, OrderError> _prepare_manual(Request request)
{
  const auto parsed = parse(request);
  if (!parsed) {
    return std::unexpected(parsed.error());
  }

  const auto validated = validate(*parsed);
  if (!validated) {
    return std::unexpected(validated.error());
  }

  return price(*validated);
}

Receipt manual(Request request)
{
  const auto quote = _prepare_manual(request);
  if (!quote) {
    return std::unexpected(quote.error());
  }

  return authorize(*quote);
}
```

### ryx

The same preparation runner is used in synchronous and asynchronous workflows.

```cpp
auto _prepare_ryx(Request request)
{
  return ryx::run<"ParseFailed">([request] { return parse(request); })
      .next<"ValidationFailed">(validate)
      .next<"PricingFailed">(price);
}

Receipt match(Request request)
{
  return _match(_prepare_ryx(request).next<"AuthorizationFailed">(authorize));
}

Receipt materialized(Request request)
{
  ryx::Result outcome =
      _prepare_ryx(request).next<"AuthorizationFailed">(authorize);

  return _inspect(outcome);
}
```

`_match` handles every tagged failure and `_inspect` extracts the value or original cause from the result, using the same approach as the trading benchmark.

The complete implementations are in [workflow.cpp](payments/workflow.cpp).

### Asynchronous payments

The asynchronous benchmark replaces authorization with a coroutine that completes immediately:

```cpp
ryx::task<Receipt> authorize_async(Quote quote)
{
  co_return authorize(quote);
}
```

Manual composition:

```cpp
ryx::task<Receipt> _manual_async(Request request)
{
  const auto quote = _prepare_manual(request);
  if (!quote) {
    co_return std::unexpected(quote.error());
  }

  co_return co_await authorize_async(*quote);
}

Receipt manual_async(Request request)
{
  return _wait(_manual_async(request));
}
```

ryx composition:

```cpp
Receipt match_async(Request request)
{
  return _wait(
      _match(_prepare_ryx(request).next<"AuthorizationFailed">(authorize_async)));
}

Receipt materialized_async(Request request)
{
  return _wait(_prepare_ryx(request).next<"AuthorizationFailed">(authorize_async));
}
```

All three use `ryx::task` and the same coroutine driver. `_wait` awaits the task or runner and returns its receipt. No I/O or waiting occurs in the fast asynchronous benchmark.

### Scenarios

| Scenario | Execution |
| --- | --- |
| Success | Complete all four operations and return the receipt. |
| Parse failure | Invalid quantity or price string. Skip the remaining operations. |
| Credit rejected | Complete preparation, then reject authorization. |

Each scenario cycles through four different orders.

### Payment results

Maintainer reference run (ns/order, median of five 500,000-order batches):

| Scenario | Manual | ryx match | ryx result | Native monadic | Manual tagged |
| --- | ---: | ---: | ---: | ---: | ---: |
| Sync success | 27.36 | 30.50 | 31.58 | 32.72 | 27.19 |
| Sync parse failure | 8.52 | 14.68 | 14.18 | 13.60 | 12.63 |
| Sync credit rejected | 27.67 | 31.09 | 30.89 | 32.77 | 27.48 |
| Async success | 56.55 | 62.93 | 58.04 | 60.25 | 57.57 |
| Async parse failure | 33.44 | 33.32 | 35.74 | 38.76 | 33.87 |
| Async credit rejected | 56.19 | 61.60 | 59.66 | 60.82 | 58.00 |

All synchronous payment paths recorded zero heap allocations.

Asynchronous allocations per order (calls / requested bytes):

| Scenario | Manual | ryx match | ryx result | Native monadic | Manual tagged |
| --- | ---: | ---: | ---: | ---: | ---: |
| Success | 3 / 264 B | 3 / 352 B | 3 / 416 B | 3 / 264 B | 3 / 280 B |
| Parse failure | 2 / 208 B | 2 / 296 B | 2 / 360 B | 2 / 208 B | 2 / 224 B |
| Credit rejected | 3 / 264 B | 3 / 352 B | 3 / 416 B | 3 / 264 B | 3 / 280 B |

The parse-failure paths skip the authorization allocation. In these
measurements match requests 88 additional bytes per order over manual
composition; materialization requests 152. Requested bytes are cumulative
allocation sizes, not peak memory. The immediate async workload does not
perform external suspension; see the async storage track for that.

## Simulated payment latency

The delayed payment benchmark substitutes a blocking wait inside authorization to simulate a service response. No HTTP, network or external service is involved.

```cpp
ryx::task<Receipt> authorize_after(
    Quote quote, std::chrono::milliseconds delay)
{
  if (delay.count() > 0) {
    std::this_thread::sleep_for(delay);
  }

  co_return authorize(quote);
}
```

The manual coroutine awaits `authorize_after`. The ryx implementation appends it to the preparation runner.

```cpp
auto _delayed_plan(DelayedRequest request)
{
  return _prepare_ryx(request.order).next<"AuthorizationFailed">(
      [delay = request.delay](const Quote& quote) {
        return authorize_after(quote, delay);
      });
}
```

The benchmark processes the same $95 payment with six delays. Times below are in milliseconds, using the median of three complete requests per implementation and delay.

| Wait (ms) | Manual (ms) | ryx match (ms) | Delta (ms) | ryx result (ms) | Delta (ms) |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 0.000156 | 0.000168 | +0.000012 | 0.000178 | +0.000022 |
| 10 | 10.067715 | 10.127888 | +0.060173 | 10.121403 | +0.053688 |
| 100 | 100.122428 | 100.126588 | +0.004160 | 100.148232 | +0.025804 |
| 300 | 300.119370 | 300.124048 | +0.004678 | 300.115172 | -0.004198 |
| 500 | 500.127358 | 500.205762 | +0.078404 | 500.127980 | +0.000622 |
| 1,000 | 1000.274082 | 1000.196167 | -0.077915 | 1000.208853 | -0.065229 |

The 500 ms and 1,000 ms requests complete in approximately the same time across all implementations.

The observed deltas include timer and wake-up variability, which is much larger than the overhead measured by the fast benchmarks.

## Run

The standalone runner requires Python 3 and a C++23 compiler. It builds
separate timing and allocation binaries from the existing sources, without
LTO. From the repository root:

```sh
python3 benchmarks/run.py
python3 benchmarks/run.py trading --tails
python3 benchmarks/run.py payments
python3 benchmarks/run.py context
python3 benchmarks/run.py async
python3 benchmarks/run.py delayed
```

All fast tracks run by default. Delayed payments are opt-in because sleep
and wake-up jitter do not help identify nanosecond-scale overhead.

```sh
CXX=g++ python3 benchmarks/run.py --iterations 1000000 --cpu 2
python3 benchmarks/run.py context --against ../ryx-before --repeats 3
python3 benchmarks/run.py async --against ../ryx-before --repeats 3
```

Choose an available logical CPU. For a hybrid Intel CPU, use the same
physical core type across comparisons. The comparison option builds identical
benchmark sources against the previous typed-context headers and the current
headers. Repeated comparisons alternate version order and report every run.

To wire the existing justfile's `bench` recipe to all fast tracks:

```just
bench iterations="500000":
    python3 benchmarks/run.py all --iterations {{iterations}}
```

## Measurement

- Fast timing: warm up every implementation, then five rotating batches.
  The primary figure is the median batch average, measured in ns/operation.
- Paired deltas: median of per-round differences against manual or manual
  tagged composition. They need not equal differences of the displayed medians.
- Min/max batch: observed range of average timings, not confidence intervals.
  Mops/s is one thousand divided by median ns/operation.
- Individual-event latency: separate clock-instrumented pass, including a
  clock-only reference. Do not use this pass to infer isolated library cost.
- Allocation counting: separate instrumented executables. All fast workloads
  measure requested C++ allocation bytes and count; allocation timing is
  excluded from the reported speed.
- Domain functions and workflows compile separately without LTO. The timed
  loops consume their outcomes, check checksums and verify state. All
  implementations use the same input data.

## Files

| File | Purpose |
| --- | --- |
| [trading/market.cpp](trading/market.cpp) | Market operations |
| [trading/workflow.cpp](trading/workflow.cpp) | Trading implementations |
| [trading/main.cpp](trading/main.cpp) | Market feed and measurements |
| [payments/order.cpp](payments/order.cpp) | Payment operations |
| [payments/workflow.cpp](payments/workflow.cpp) | Payment implementations and coroutine driver |
| [payments/main.cpp](payments/main.cpp) | Fast payment measurements |
| [payments/delayed.cpp](payments/delayed.cpp) | Simulated latency measurements |
| [allocations.cpp](allocations.cpp) | Allocation counting |
| [context.cpp](context.cpp) | Context construction, success/failure propagation and allocation counts |
| [async_storage.cpp](async_storage.cpp) | Coroutine payloads, real suspension and requested heap bytes |
| [timing.hpp](timing.hpp) | Paired batch measurements |
| [run.py](run.py) | Build and run benchmark tracks |
| [audit.py](audit.py) | Compare versions and inspect compiler output |

## Bottleneck audit

```sh
just bench-audit
python3 benchmarks/audit.py --iterations 500000 --repeats 5 --cpu 2
python3 benchmarks/audit.py --against ../ryx-previous
```

The audit compares all ten fast scenarios with the corresponding handwritten C++ implementation. It ranks the median of the paired timing differences and prints the observed minimum and maximum. A range crossing zero means some samples favored each implementation.

Allocation counting runs in separate executables. The report gives additional calls and requested bytes per operation. It also records the workflow entry symbols' machine-code sizes, compiler-estimated stack usage, object sizes and disassembly under `build/audit/`. Stack estimates and symbol sizes exclude callees. Requested heap bytes aren't peak resident memory.

With `--against`, both versions compile against the current benchmark source using the same flags. The audit alternates execution order and reports changes in incremental overhead. Non-overlapping observed timing ranges are a screening signal, not a statistical guarantee.

The audit requires Python 3.10+, a C++23 GCC-compatible compiler with `-fstack-usage`, and GNU binutils. CPU pinning is optional on Linux. Hardware counters are outside this audit. The library headers and ordinary benchmark commands have no new dependencies.

## Context benchmark

The context microbenchmark includes plan construction, execution, terminal
handling, and destruction. It validates the attached contexts and checks a
checksum of all results. It covers the empty context, a short string, a
long text literal, a nested chain with no context, three nested strings, and mixed metadata. Success and failure are measured
separately. Use separate binaries for timing and allocation counting.

```sh
mkdir -p build
g++ -std=c++23 -O3 -DNDEBUG -fno-exceptions -fno-rtti -Iinclude \
  benchmarks/context.cpp -o build/context
g++ -std=c++23 -O3 -DNDEBUG -fno-exceptions -fno-rtti -Iinclude \
  -DRYX_BENCH_ALLOCATIONS benchmarks/context.cpp benchmarks/allocations.cpp \
  -o build/context-alloc
./build/context 500000
./build/context-alloc 500000
```

For an apples-to-apples comparison against the original text-only context,
compile the same source against the previous headers with
`-DRYX_BENCH_TEXT_ONLY`. Repeat with the allocation instrumentation enabled.
Timing includes the indirect workflow invocation; allocation counts exclude
the benchmark's reporting. Compilers can eliminate unused context work in
these small workflows, so these numbers are specific to the benchmark.

Failure context is now an owned, heterogeneous tuple; an empty context has no
diagnostic storage overhead. A field with its own heap allocation (such as a
long string, vector or stack trace) can still allocate. Context fields are
owned when `.ctx(value)` is called. Character arrays of up to 64 bytes
(including any terminator) are snapshotted inline; the public failure
still contains an owning `std::string`, constructed only on failure.
Pointers, string views and larger character arrays retain eager string
ownership. A dynamic number of breadcrumbs can be attached as one vector
field.

## Async terminal storage

The final stage of an async chain can be consumed directly by a synchronous
terminal handler. Small returned values (up to 256 bytes, including the
result discriminator) need not occupy a retained slot in the coroutine
frame. Larger values remain in the frame to limit additional stack usage.
Suspending handlers retain their arguments as before.

The storage microbenchmark compares a handwritten coroutine with ryx match
for 8-byte, 128-byte and 1024-byte payloads. Each runs both immediate
completion and a controlled suspend/resume through ManualEvent. It includes the
driver, chain and operation coroutine allocations and validates all
outcomes. It measures requested heap bytes, not peak RSS or allocator
usable size.

```sh
g++ -std=c++23 -O3 -DNDEBUG -fno-exceptions -fno-rtti -Iinclude \
  -Itests/harness benchmarks/async_storage.cpp -o build/async-storage
g++ -std=c++23 -O3 -DNDEBUG -fno-exceptions -fno-rtti -Iinclude \
  -Itests/harness -DRYX_BENCH_ALLOCATIONS benchmarks/async_storage.cpp \
  benchmarks/allocations.cpp -o build/async-storage-alloc
./build/async-storage 250000
./build/async-storage-alloc 50000
```

For an incremental comparison, build these same sources against the previous
typed-context headers as well. Run the timing binaries repeatedly in
alternating order on the same CPU.
