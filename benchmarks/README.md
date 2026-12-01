# ryx benchmarks

ryx is a header-only C++23 library for composing fallible operations with compile-time failure tags and automatic error propagation. The benchmarks compare ryx with manual `std::expected` checks in two workloads: trading and payment processing.

## TL;DR

On an Intel Core i7-1255U with GCC 16.1.0, the successful four-stage workflows produce the following results using `.match()`:

| Workload | Manual | ryx | Additional time |
| --- | ---: | ---: | ---: |
| Trading | 22.23 ns | 24.04 ns | **1.81 ns** |
| Synchronous payment | 26.80 ns | 33.40 ns | **6.61 ns** |
| Asynchronous payment | 54.42 ns | 57.07 ns | **2.65 ns** |

**Should I use ryx?** Yes. The benchmarks measure the cost of automatic error propagation and exhaustive, typed failure handling in nanoseconds. Across all fast scenarios, the largest positive delta is 9.13 ns with `.match()` and 13.41 ns with `ryx::Result`.

**Can I use it for low-latency trading?** The trading benchmark processes 41.59 million accepted in-memory market events per second on one thread, with a p99 of 33 ns and zero heap allocations. The manual implementation processes 44.98 million events per second with a p99 of 30 ns.

**Will my 500 ms request become 625 ms?** No. A percentage measured against a 27 ns workflow does not apply to a 500 ms request. If a runner adds 7 ns to that request, it takes 500.000007 ms, approximately 0.0000014% longer. The simulated payment benchmark confirms that all three implementations complete in approximately 500 ms when authorization waits 500 ms.

**Does ryx allocate?** None of the synchronous trading or payment scenarios allocate on the heap. The asynchronous payment benchmarks make the same number of allocations as manual coroutine composition, although their coroutine frames request more bytes.

**Should I use `.match()` or `ryx::Result`?** Use `.match()` when handling the outcome immediately. Use `ryx::Result` when the caller needs to retain or inspect the typed outcome. Both are measured below.

## What is measured?

Every comparison uses the same domain operations, input data and return type.

| Implementation | Execution |
| --- | --- |
| Manual | Check each `std::expected` and return early on failure. |
| ryx match | Execute a tagged runner using exhaustive match handlers. |
| ryx result | Materialize a typed result and inspect its value or failure variant. |

The measured work includes construction, execution, outcome handling and destruction. The runners use compile-time tags without optional messages or diagnostic context.

Absolute deltas in the tables are relative to manual C++.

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

The terminal handlers return the original cause so all three implementations expose the same `Outcome`.

### Scenarios

| Scenario | Execution |
| --- | --- |
| Order accepted | Valid quote. Update the book and produce an order. |
| No signal | Ask above 125 ticks. Update the book without producing an order. |
| Malformed packet | Receive 23 bytes instead of 24. Stop at decoding. |
| Risk rejected | Update the book, then reject the order against the quantity limit. |

The input feed is generated before timing. Each sample starts with an empty book and retains its state between events. The benchmark checks the final book state and a checksum of the returned outcomes.

### Trading results

Time per event in nanoseconds, median of five batches of 500,000 events.

| Scenario | Manual | ryx match | Delta | ryx result | Delta |
| --- | ---: | ---: | ---: | ---: | ---: |
| Order accepted | 22.23 | 24.04 | +1.81 | 24.52 | +2.29 |
| No signal | 19.16 | 19.24 | +0.08 | 19.61 | +0.45 |
| Malformed packet | 6.08 | 7.21 | +1.13 | 7.74 | +1.66 |
| Risk rejected | 28.09 | 26.74 | -1.35 | 33.96 | +5.87 |

Throughput, in events per second:

| Scenario | Manual | ryx match | ryx result |
| --- | ---: | ---: | ---: |
| Order accepted | 44,978,797 | 41,593,403 | 40,785,875 |
| No signal | 52,204,431 | 51,979,261 | 50,999,628 |
| Malformed packet | 164,416,193 | 138,646,104 | 129,216,295 |
| Risk rejected | 35,603,095 | 37,402,339 | 29,450,452 |

Throughput equals one billion divided by the average nanoseconds per event. These are single-threaded, in-memory market events; no orders are sent to an exchange.

#### Individual-event latency

The benchmark separately measures every event with two clock reads and sorts the durations.

p50, p99 and p99.9 are the times within which at least 50%, 99% and 99.9% of events finish. Max is the slowest observed event.

| Scenario | Implementation | p50 (ns) | p99 (ns) | p99.9 (ns) | Max (ns) |
| --- | --- | ---: | ---: | ---: | ---: |
| Order accepted | Manual | 23 | 30 | 110 | 24,382 |
| | ryx match | 26 | 33 | 123 | 24,307 |
| | ryx result | 26 | 32 | 123 | 25,834 |
| No signal | Manual | 35 | 48 | 50 | 14,790 |
| | ryx match | 23 | 31 | 110 | 27,066 |
| | ryx result | 24 | 30 | 111 | 26,182 |
| Malformed packet | Manual | 12 | 16 | 26 | 20,381 |
| | ryx match | 14 | 33 | 52 | 43,181 |
| | ryx result | 13 | 19 | 31 | 22,186 |
| Risk rejected | Manual | 25 | 32 | 104 | 22,626 |
| | ryx match | 27 | 35 | 127 | 47,229 |
| | ryx result | 25 | 34 | 97 | 29,573 |

For accepted orders, at least 495,000 of the 500,000 measured events finish within 33 ns with ryx match. Individual-event timings include clock reads and system interruptions.

**Allocations:** all three implementations recorded zero heap allocations and zero requested heap bytes in every trading scenario.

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

Time per order in nanoseconds, median of five batches of 500,000 orders.

**Synchronous**

| Scenario | Manual | ryx match | Delta | ryx result | Delta |
| --- | ---: | ---: | ---: | ---: | ---: |
| Success | 26.80 | 33.40 | +6.61 | 34.50 | +7.70 |
| Parse failure | 8.22 | 17.35 | +9.13 | 17.91 | +9.69 |
| Credit rejected | 26.58 | 35.43 | +8.85 | 35.39 | +8.80 |

**Asynchronous**

| Scenario | Manual | ryx match | Delta | ryx result | Delta |
| --- | ---: | ---: | ---: | ---: | ---: |
| Success | 54.42 | 57.07 | +2.65 | 57.80 | +3.38 |
| Parse failure | 33.76 | 34.70 | +0.94 | 39.49 | +5.73 |
| Credit rejected | 51.45 | 60.26 | +8.82 | 64.85 | +13.41 |

#### Allocations

All synchronous payment paths recorded zero heap allocations.

Asynchronous allocations per order (calls / requested bytes):

| Scenario | Manual | ryx match | ryx result |
| --- | ---: | ---: | ---: |
| Success | 3 / 280 B | 3 / 456 B | 3 / 640 B |
| Parse failure | 2 / 216 B | 2 / 392 B | 2 / 576 B |
| Credit rejected | 3 / 280 B | 3 / 456 B | 3 / 640 B |

The successful and credit-rejected paths allocate the driver, workflow and authorization coroutines. Parse failure skips authorization, leaving two allocations.

Compared with manual composition, ryx match requests 176 additional bytes and ryx result 360 additional bytes per order. The allocation count stays the same.

Requested bytes are cumulative allocation sizes, rather than peak memory.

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
| 0 | 0.000132 | 0.000135 | +0.000003 | 0.000172 | +0.000040 |
| 10 | 10.082479 | 10.137111 | +0.054632 | 10.163637 | +0.081158 |
| 100 | 100.212927 | 100.105768 | -0.107159 | 100.129599 | -0.083328 |
| 300 | 300.131263 | 300.198490 | +0.067227 | 300.103390 | -0.027873 |
| 500 | 500.083601 | 500.075225 | -0.008376 | 500.100301 | +0.016700 |
| 1,000 | 1000.178457 | 1000.071741 | -0.106716 | 1000.183667 | +0.005210 |

The 500 ms and 1,000 ms requests complete in approximately the same time across all implementations.

The observed deltas include timer and wake-up variability, which is much larger than the overhead measured by the fast benchmarks.

## Run

From the repository root:

```sh
just bench
```

| Command | Workload |
| --- | --- |
| `just bench-trading` | Trading |
| `just bench-payments` | Fast and delayed payments |
| `just bench-payments-fast` | Synchronous and asynchronous payments |
| `just bench-delays` | Simulated authorization delays |
| `just bench 1000000` | All benchmarks with one million events or orders per fast sample |

The benchmark requires a C++23 compiler and has no external benchmark dependencies.

Select the compiler:

```sh
CXX=g++ just bench
```

Save the output:

```sh
just bench | tee benchmarks/results.txt
```

## Measurement

```text
CPU: Intel Core i7-1255U
Compiler: GCC 16.1.0
Flags: -std=c++23 -O3 -DNDEBUG -fno-exceptions -fno-rtti
```

- Fast timing: warm-up, then five batches of 500,000 operations per implementation and scenario. Divide each elapsed batch time by its operation count and report the median of the five averages.
- Individual latency: separate per-event timing pass using `std::chrono::steady_clock`.
- Allocation counting: separate executables intercept C++ allocation calls. Trading measures the full feed; payments measure the four orders in each scenario.
- Delayed payments: median of three complete requests for each configured delay.
- Domain functions and workflows compile in separate translation units without LTO. The timed loops consume the outcomes in a checksum and verify the results. Implementation order rotates between rounds.

Absolute differences use unrounded timings. The benchmark also prints relative percentages, calculated as `delta_ns / manual_ns * 100`. They describe each measured workload.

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
