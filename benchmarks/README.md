# Benchmarks

`just bench [iterations]` prints timing, allocations and object sizes. Choose a
compiler with `CXX` and a reference checkout with
`RYX_BENCH_INCLUDE=/path/to/checkout/include`.

The timing and allocation matrices cover flat 1-, 4-, 8- and 16-stage workflows
with synchronous stages or an async first stage. Eight-stage cases also cover
middle, last and all-async stages. Eight-stage nested chains and chains with
one or three context strings run in every mode. Separate `match_msg` and
`result_msg` cases attach a static message to each of eight stages. Each case checks success and distinct first, middle and last
failures. Flat cases compare exhaustive match and materialized outcome against
direct execution. The direct implementation reports the failing stage without
building a tagged diagnostic. Synchronous and eight-stage async cases also compare a manually
unrolled sequence of checks. The historical CSVs predate these cases.

Timing reports the median and range of five samples, including chain construction
and destruction. Both implementations call the same operations in a separate
translation unit, use the same async driver and perform no I/O. Allocation
measurements run in a separate binary. They count ordinary and aligned C++
allocation calls, requested bytes and peak live requested bytes for one workflow,
including the async driver. `just bench-check` caps allocation calls for all context-free workflows, including nested chains, static messages
and materialized outcomes. Sync allows zero. Async allows one driver and one
executor plus one allocation per asynchronous stage reached before failure. Object sizes cover
chains up to 64 stages and include a stateless chain.

```sh
just bench 50000
just bench-check
just bench-sync 1000000
just bench-size --stages 8 --modes sync first last all
```

`bench-sync` isolates the eight-stage sync workflow. Each sample prints the
loop, unrolled manual checks, then Ryx. `bench-size` uses GNU
`size` and `/usr/bin/time` to report compiler time and peak RSS, object size, and
linked section sizes with section garbage collection. It accepts `--terminals`
and `--no-exceptions`. Compare runs using the same compiler, settings and input
count. [Recorded measurements](results/README.md) describe the original runs.
