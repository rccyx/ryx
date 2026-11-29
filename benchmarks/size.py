#!/usr/bin/env python3

import argparse
import csv
from itertools import product
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

BENCH = Path(__file__).resolve().parent
ROOT = BENCH.parent
COLUMNS = (
    "stages", "mode", "terminal", "compile_seconds", "compiler_peak_rss_kib",
    "object_bytes", "linked_text_bytes", "linked_data_bytes", "linked_bss_bytes",
    "file_bytes",
)


def _capture(command: list[str]) -> str:
    return subprocess.check_output(command, text=True).strip()


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", default=os.environ.get("CXX", "c++"))
    parser.add_argument("--include", type=Path,
                        default=os.environ.get("RYX_BENCH_INCLUDE", ROOT / "include"))
    parser.add_argument("--stages", type=int, nargs="+", default=[1, 4, 8, 16, 32, 64])
    parser.add_argument("--modes", nargs="+", default=["sync", "first"],
                        choices=["sync", "first", "middle", "last", "all"])
    parser.add_argument("--terminals", nargs="+", default=["manual", "match", "result"],
                        choices=["manual", "match", "result"])
    parser.add_argument("--no-exceptions", action="store_true")
    args = parser.parse_args()
    if any(n < 1 or n > 99 for n in args.stages):
        parser.error("stage counts must be in 1..99")
    if not (args.include / "ryx/ryx.hpp").is_file():
        parser.error("--include must contain ryx/ryx.hpp")

    cxx = [
        args.compiler, "-std=c++23", "-O3", "-DNDEBUG", "-ffunction-sections",
        "-fdata-sections", "-I", str(args.include), "-I", str(BENCH / "support"),
        "-I", str(ROOT / "tests/harness"),
    ]
    if args.no_exceptions:
        cxx += ["-fno-exceptions", "-fno-rtti"]
    print(_capture([args.compiler, "--version"]).splitlines()[0], file=sys.stderr)

    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(COLUMNS)
    with TemporaryDirectory(prefix="ryx-size-") as tmp:
        work = Path(tmp)
        ops = str(work / "operations.o")
        obj = work / "case.o"
        binary = work / "case"
        probe = str(BENCH / "diagnostics/footprint.cpp")
        subprocess.run([*cxx, "-c", str(BENCH / "support/operations.cpp"),
                        "-o", ops], check=True)

        for depth, mode, terminal in product(args.stages, args.modes, args.terminals):
            defines = [
                f"-DRYX_BENCH_DEPTH={depth}", f"-DRYX_BENCH_MODE={mode}",
                f"-DRYX_BENCH_{terminal.upper()}",
            ]
            timer = work / "time"
            subprocess.run(
                ["/usr/bin/time", "-f", "%e,%M", "-o", str(timer), *cxx,
                 *defines, "-c", probe, "-o", str(obj)], check=True,
            )
            subprocess.run([*cxx, "-Wl,--gc-sections", str(obj), ops,
                            "-o", str(binary)], check=True)
            for fail, expected in [(-1, 17 + depth), (depth - 1, 1_000_000_000 + depth)]:
                if int(_capture([str(binary), "17", str(fail)])) != expected:
                    raise SystemExit(f"{depth}/{mode}/{terminal}/{fail}: incorrect outcome")
            seconds, rss = timer.read_text().strip().split(",")
            text, data, bss = _capture(["size", str(binary)]).splitlines()[-1].split()[:3]
            writer.writerow((depth, mode, terminal, seconds, rss, obj.stat().st_size,
                             text, data, bss, binary.stat().st_size))
            sys.stdout.flush()


if __name__ == "__main__":
    main()
