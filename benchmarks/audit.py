#!/usr/bin/env python3

import argparse
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
import os
import re
import shlex
import statistics
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
FLAGS = ["-std=c++23", "-O3", "-DNDEBUG", "-fno-exceptions", "-fno-rtti"]
CXX = shlex.split(os.environ.get("CXX", "c++"))
WORKLOADS = {"trading": "market", "payments": "order"}
NAMES = ["manual", "match", "materialized", "native", "manual_tagged"]
GROUPS = {"Trading": 5, "Synchronous": 3, "Asynchronous": 3}


@dataclass(frozen=True, order=True)
class Case:
    group: str
    scenario: str


@dataclass(frozen=True)
class Footprint:
    calls: float
    bytes: float


@dataclass(frozen=True)
class Timing:
    manual: float
    match: float
    materialized: float
    native: float
    manual_tagged: float


@dataclass
class Measurement:
    timings: list[Timing] = field(default_factory=list)
    heap: dict[int, Footprint] = field(default_factory=dict)


@dataclass
class Audit:
    directory: Path
    include: Path
    measurements: dict[Case, Measurement] = field(
        default_factory=lambda: defaultdict(Measurement)
    )


@dataclass(frozen=True)
class Delta:
    case: Case
    method: str
    manual_ns: float
    ryx_ns: float
    overhead: float
    minimum: float
    maximum: float
    native_heap: Footprint
    ryx_heap: Footprint

    @property
    def calls(self) -> float:
        return self.ryx_heap.calls - self.native_heap.calls

    @property
    def bytes(self) -> float:
        return self.ryx_heap.bytes - self.native_heap.bytes


def _command(argv: list[str]) -> str:
    return subprocess.check_output(argv, cwd=ROOT, text=True)


def _build(audit: Audit) -> None:
    audit.directory.mkdir(parents=True, exist_ok=True)
    flags = CXX + FLAGS + [
        "-I" + str(audit.include), "-Itests/harness", "-Ibenchmarks"
    ]
    for workload, domain in WORKLOADS.items():
        path = ROOT / "benchmarks" / workload
        obj = audit.directory / f"{workload}.o"
        _command(flags + ["-fstack-usage", "-c", str(path / "workflow.cpp"),
                          "-o", str(obj)])
        common = flags + ["-DRYX_BENCH_AUDIT", str(path / "main.cpp"),
                          str(path / f"{domain}.cpp"), str(obj)]
        _command(common + ["-o", str(audit.directory / workload)])
        _command(common + ["-DRYX_BENCH_ALLOCATIONS", "benchmarks/allocations.cpp",
                           "-o", str(audit.directory / f"{workload}-alloc")])
        assembly = _command(["objdump", "-drC", str(obj)])
        (audit.directory / f"{workload}.asm").write_text(assembly)


def _collect(audit: Audit, output: str) -> None:
    for line in output.splitlines():
        fields = line.split(",")
        if fields[0] == "RYX_SAMPLE":
            _, group, scenario, *samples = fields
            case = Case(group, scenario)
            audit.measurements[case].timings.append(
                Timing(*map(float, samples))
            )
        elif fields[0] == "RYX_ALLOC":
            _, group, scenario, impl, calls, size, count = fields
            case = Case(group, scenario)
            audit.measurements[case].heap[int(impl)] = Footprint(
                int(calls) / int(count), int(size) / int(count)
            )


def _measure(audit: Audit, iterations: int) -> None:
    for workload in WORKLOADS:
        args = [str(audit.directory / workload), str(iterations)]
        if workload == "trading":
            args.append("--batch-only")
        _collect(audit, _command(args))


def _heap(audit: Audit, iterations: int) -> None:
    for workload in WORKLOADS:
        _collect(audit, _command(
            [str(audit.directory / f"{workload}-alloc"), str(iterations)]
        ))


def _validate(audit: Audit, repeats: int) -> None:
    for group, count in GROUPS.items():
        cases = [m for case, m in audit.measurements.items() if case.group == group]
        if len(cases) != count:
            raise ValueError(f"{group}: expected {count} cases, found {len(cases)}")
        for measurement in cases:
            if len(measurement.timings) != 5 * repeats:
                raise ValueError(f"{group}: incomplete timing samples")
            if set(measurement.heap) != set(range(len(NAMES))):
                raise ValueError(f"{group}: incomplete allocation measurements")


def _deltas(audit: Audit) -> list[Delta]:
    rows = []
    for case, m in audit.measurements.items():
        for index, method in enumerate(NAMES[1:], 1):
            native = [s.manual for s in m.timings]
            ryx = [getattr(s, method) for s in m.timings]
            paired = [b - a for a, b in zip(native, ryx, strict=True)]
            rows.append(Delta(case, method, statistics.median(native),
                              statistics.median(ryx), statistics.median(paired),
                              min(paired), max(paired),
                              m.heap[0], m.heap[index]))
    return sorted(rows, key=lambda row: row.overhead, reverse=True)


def _report(audit: Audit) -> None:
    print(f"\n{audit.directory.name}: ranked by paired median overhead")
    print(f"{'Case':34} {'Method':13} {'C++ ns':>9} {'Method ns':>9} "
          f"{'Extra ns':>9} {'Pair range ns':>19} {'Calls':>7} {'Heap B':>8}")
    rows = _deltas(audit)
    for row in rows:
        case = f"{row.case.group}/{row.case.scenario}"
        print(f"{case:34} {row.method:13} {row.manual_ns:9.2f} {row.ryx_ns:9.2f} "
              f"{row.overhead:+9.2f} [{row.minimum:+7.2f},{row.maximum:+7.2f}] "
              f"{row.calls:+7.2f} {row.bytes:+8.1f}")
    print("Extra ns = median of paired differences. Pair range is observed spread.")
    print("Calls and Heap B are per operation above native C++ (requested bytes).")
    print("Largest additional heap requests (native / method bytes per operation):")
    for row in sorted(rows, key=lambda r: r.bytes, reverse=True)[:3]:
        print(f"  {row.case.group}/{row.case.scenario} {row.method}: "
              f"{row.native_heap.bytes:.1f} / {row.ryx_heap.bytes:.1f} B, "
              f"{row.native_heap.calls:g} / {row.ryx_heap.calls:g} allocations")


def _symbols(obj: Path) -> dict[str, int]:
    symbols: dict[str, int] = {}
    output = _command(["nm", "-S", "-C", "--defined-only", str(obj)])
    for line in output.splitlines():
        match = re.fullmatch(r"[0-9a-fA-F]+ ([0-9a-fA-F]+) T (.+)", line)
        if match:
            symbols[match[2]] = int(match[1], 16)
    return symbols


def _code(audit: Audit) -> None:
    print(f"\n{audit.directory.name}: compiler footprint")
    print(f"{'Entry point':34} {'Code B':>9} {'Stack B':>9} {'Stack kind'}")
    for workload in WORKLOADS:
        obj = audit.directory / f"{workload}.o"
        stack = {}
        for line in obj.with_suffix(".su").read_text().splitlines():
            name, size, kind = line.rsplit("\t", 2)
            match = re.search(r"\b(bench::(?:trading::)?\w+)\(Request\)$", name)
            if match:
                stack[match[1]] = (size, kind)
        namespace = "bench::trading::" if workload == "trading" else "bench::"
        for name, size in _symbols(obj).items():
            if not name.startswith(namespace) or "(bench::" not in name:
                continue
            entry = name.split("(")[0]
            suffix = entry.removeprefix(namespace)
            if suffix not in NAMES and suffix not in [n + "_async" for n in NAMES]:
                continue
            used, kind = stack.get(entry, ("n/a", "not reported"))
            print(f"{entry:34} {size:9d} {used:>9} {kind}")
        print(_command(["size", str(obj)]).rstrip())
    print("Code B counts the entry symbol, excluding callees and cold clones.")
    print("Stack B is the compiler's per-function estimate, excluding callee frames.")
    print(f"Disassembly: {audit.directory}/*.asm")


def _compare(current: Audit, previous: Audit) -> None:
    before = {(row.case, row.method): row for row in _deltas(previous)}
    after = _deltas(current)
    print("\nChange in overhead vs baseline (negative is lower)")
    print(f"{'Case':34} {'Method':13} {'ns':>9} {'Calls':>7} {'Heap B':>8} Observed range")
    for row in sorted(after, key=lambda r: r.overhead - before[r.case, r.method].overhead,
                      reverse=True):
        old = before[row.case, row.method]
        signal = "overlap"
        if row.minimum > old.maximum:
            signal = "higher"
        elif row.maximum < old.minimum:
            signal = "lower"
        case = f"{row.case.group}/{row.case.scenario}"
        print(f"{case:34} {row.method:13} {row.overhead - old.overhead:+9.2f} "
              f"{row.calls - old.calls:+7.2f} {row.bytes - old.bytes:+8.1f} {signal}")


def main() -> None:
    parser = argparse.ArgumentParser(description="Measure ryx against handwritten C++")
    parser.add_argument("--iterations", type=int, default=200_000)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--against", type=Path, help="previous ryx checkout")
    parser.add_argument("--cpu", type=int, help="pin benchmark children to this Linux CPU")
    args = parser.parse_args()
    if not 1 <= args.iterations <= 10_000_000 or args.repeats < 1:
        parser.error("iterations must be 1..10000000 and repeats must be positive")
    root = ROOT / "build" / "audit"
    current = Audit(root / "current", ROOT / "include")
    audits = [current]
    if args.against is not None:
        previous = args.against.resolve() / "include"
        if not (previous / "ryx" / "ryx.hpp").is_file():
            parser.error("--against must point to a ryx source checkout")
        audits.append(Audit(root / "baseline", previous))
    if args.cpu is not None:
        if not hasattr(os, "sched_getaffinity") or args.cpu not in os.sched_getaffinity(0):
            parser.error("--cpu must be a logical CPU available to this process")
        os.sched_setaffinity(0, {args.cpu})
    if Path("/proc/cpuinfo").is_file():
        cpu = re.search(r"^model name\s*:\s*(.+)$",
                        Path("/proc/cpuinfo").read_text(), re.MULTILINE)
        if cpu:
            print(cpu[1])
    print(_command(CXX + ["--version"]).splitlines()[0], flush=True)
    print(" ".join(FLAGS), flush=True)
    print(f"{args.iterations} operations per batch, {args.repeats * 5} paired rounds",
          flush=True)
    for audit in audits:
        print(f"Building {audit.directory.name}", flush=True)
        _build(audit)
        _heap(audit, args.iterations)
    for repeat in range(args.repeats):
        print(f"Measuring {repeat + 1}/{args.repeats}", flush=True)
        for audit in audits[::1 if repeat % 2 == 0 else -1]:
            _measure(audit, args.iterations)
    for audit in audits:
        _validate(audit, args.repeats)
        _report(audit)
        _code(audit)
    if len(audits) == 2:
        _compare(current, audits[1])


if __name__ == "__main__":
    try:
        main()
    except (OSError, subprocess.CalledProcessError, ValueError) as exc:
        sys.exit(f"audit: {exc}")
