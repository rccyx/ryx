#!/usr/bin/env python3

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
FLAGS = ["-std=c++23", "-O3", "-DNDEBUG", "-fno-exceptions", "-fno-rtti"]
TRACKS = {
    "trading": ["trading/main.cpp", "trading/market.cpp", "trading/workflow.cpp"],
    "payments": ["payments/main.cpp", "payments/order.cpp", "payments/workflow.cpp"],
    "context": ["context.cpp"],
    "async": ["async_storage.cpp"],
    "delayed": ["payments/delayed.cpp", "payments/order.cpp", "payments/workflow.cpp"],
}


def _run(command: list[str]) -> None:
    subprocess.run(command, cwd=ROOT, check=True)


def _build(cxx: list[str], track: str, directory: Path, include: Path,
           allocations: bool) -> Path:
    target = directory / (track + ("-alloc" if allocations else ""))
    sources = ["benchmarks/" + path for path in TRACKS[track]]
    flags = FLAGS + ["-I" + str(include), "-Ibenchmarks", "-Itests/harness"]
    if allocations:
        flags += ["-DRYX_BENCH_ALLOCATIONS"]
        sources += ["benchmarks/allocations.cpp"]
    _run(cxx + flags + sources + ["-o", str(target)])
    return target


def main() -> None:
    parser = argparse.ArgumentParser(description="Build and run ryx benchmark tracks")
    parser.add_argument("track", nargs="?", choices=["all", *TRACKS], default="all")
    parser.add_argument("--iterations", type=int, default=500_000)
    parser.add_argument("--repeats", type=int, default=1)
    parser.add_argument("--cpu", type=int, help="pin compiler and benchmark to one Linux CPU")
    parser.add_argument("--tails", action="store_true", help="include trading per-event latency")
    parser.add_argument("--against", type=Path, help="previous typed-context checkout")
    args = parser.parse_args()
    if not 1 <= args.iterations <= 10_000_000:
        parser.error("iterations must be 1..10000000")
    if args.repeats < 1:
        parser.error("repeats must be positive")
    if args.cpu is not None:
        if not hasattr(os, "sched_getaffinity") or args.cpu not in os.sched_getaffinity(0):
            parser.error("CPU must be available in the current affinity mask")
        os.sched_setaffinity(0, {args.cpu})
    cxx = shlex.split(os.environ.get("CXX", "c++"))
    if not cxx:
        parser.error("CXX must select a compiler")
    cpu_info = Path("/proc/cpuinfo")
    if cpu_info.is_file():
        cpu = re.search(r"^model name\s*:\s*(.+)$", cpu_info.read_text(), re.MULTILINE)
        if cpu:
            print("CPU:", cpu[1])
    if hasattr(os, "sched_getaffinity"):
        cpus = sorted(os.sched_getaffinity(0))
        print("CPU affinity:", cpus[0] if len(cpus) == 1 else f"{len(cpus)} logical CPUs")
    print(subprocess.check_output(cxx + ["--version"], text=True).splitlines()[0])
    print("Flags:", " ".join(FLAGS), "(no LTO)")
    print("Operations per fast batch:", args.iterations, flush=True)

    tracks = [t for t in TRACKS if t != "delayed"] if args.track == "all" else [args.track]
    versions = {"current": ROOT / "include"}
    if args.against is not None:
        include = args.against.resolve() / "include"
        if not (include / "ryx" / "ryx.hpp").is_file():
            parser.error("--against must point to a ryx checkout")
        versions = {"before": include, **versions}

    # Finish every build before timing so compilation does not alternate with measurements.
    targets = {}
    for version, include in versions.items():
        directory = ROOT / "build" / "bench" / version
        directory.mkdir(parents=True, exist_ok=True)
        for track in tracks:
            targets[version, track, False] = _build(cxx, track, directory, include, False)
            if track != "delayed":
                targets[version, track, True] = _build(cxx, track, directory, include, True)
    for track in tracks:
        for repeat in range(args.repeats):
            order = list(versions)
            if repeat % 2:
                order.reverse()
            for version in order:
                print(f"\n=== {track} / {version} / run {repeat + 1} ===", flush=True)
                command = [str(targets[version, track, False])]
                if track != "delayed":
                    command.append(str(args.iterations))
                if track == "trading":
                    command.append("--tails" if args.tails else "--batch-only")
                _run(command)
        if track != "delayed":
            for version in versions:
                print(f"\n=== {track} / {version} allocations ===", flush=True)
                _run([str(targets[version, track, True]), str(args.iterations)])


if __name__ == "__main__":
    try:
        main()
    except (OSError, subprocess.CalledProcessError) as exc:
        sys.exit(f"bench: {exc}")
