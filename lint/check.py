#!/usr/bin/env python3

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]
LIMITS = {".cpp": 350, ".hpp": 260}
INCLUDE = re.compile(r'^\s*#\s*include\s*(["<])([^">]+)[">]')
PUBLIC = {"failure.hpp", "result.hpp", "ryx.hpp", "task.hpp"}
DEPENDENCIES = {
    "attributes.hpp": set(),
    "failure.hpp": {"attributes.hpp"},
    "result.hpp": {"result/value.hpp"},
    "result/value.hpp": set(),
    "task.hpp": {"task_output.hpp"},
    "task_output.hpp": {"held.hpp"},
    "chain/context.hpp": {"attributes.hpp", "failure.hpp"},
    "chain/callback.hpp": {"task.hpp"},
    "chain/tags.hpp": {"chain/context.hpp", "failure.hpp", "result.hpp"},
    "chain/match.hpp": {"attributes.hpp", "chain/callback.hpp", "chain/tags.hpp", "failure.hpp"},
    "chain/stage.hpp": {
        "attributes.hpp",
        "chain/callback.hpp", "chain/context.hpp", "chain/tags.hpp",
        "failure.hpp", "result.hpp", "task.hpp",
    },
    "held.hpp": {"attributes.hpp"},
    "chain/execute/frames.hpp": {
        "attributes.hpp",
        "chain/callback.hpp", "chain/context.hpp", "held.hpp", "chain/stage.hpp",
    },
    "chain/execute/chain_frames.hpp": {
        "attributes.hpp", "chain/context.hpp", "chain/execute/frames.hpp",
        "chain/execute/sync.hpp", "chain/stage.hpp", "held.hpp",
    },
    "chain/execute/sync.hpp": {"attributes.hpp", "chain/callback.hpp", "chain/context.hpp"},
    "chain/execute/route.hpp": {
        "attributes.hpp",
        "chain/callback.hpp", "chain/match.hpp", "chain/tags.hpp", "held.hpp", "task.hpp",
    },
    "chain/execute/async.hpp": {
        "attributes.hpp", "chain/execute/chain_frames.hpp",
        "chain/callback.hpp", "chain/context.hpp", "chain/execute/frames.hpp",
        "chain/execute/route.hpp", "chain/execute/sync.hpp",
        "chain/match.hpp", "chain/stage.hpp", "task.hpp", "task_output.hpp",
    },
    "chain/chain.hpp": {
        "attributes.hpp",
        "chain/callback.hpp", "chain/context.hpp", "chain/execute/async.hpp",
        "chain/execute/sync.hpp", "chain/match.hpp",
        "chain/stage.hpp", "failure.hpp", "result.hpp", "task.hpp",
    },
    "ryx.hpp": {
        "chain/callback.hpp", "chain/chain.hpp", "chain/match.hpp", "chain/stage.hpp",
        "failure.hpp", "result.hpp", "task.hpp",
    },
}


def _check_file(path: Path) -> list[str]:
    lines = path.read_text(encoding="utf-8").splitlines()
    relative = path.relative_to(ROOT)
    errors = []
    limit = LIMITS[path.suffix]
    if len(lines) > limit:
        errors.append(f"{relative} has {len(lines)} lines, limit is {limit}")

    library_header = path.is_relative_to(ROOT / "include" / "ryx")
    if library_header:
        name = path.relative_to(ROOT / "include" / "ryx").as_posix()
        if name not in DEPENDENCIES:
            errors.append(f"{relative} has no include-boundary rule")
        allowed = DEPENDENCIES.get(name, set())
    else:
        allowed = PUBLIC

    for number, text in enumerate(lines, 1):
        match = INCLUDE.match(text)
        if match is None:
            continue
        delimiter, header = match.groups()
        if header.startswith("ryx/"):
            if header.removeprefix("ryx/") not in allowed:
                errors.append(f"{relative}:{number}: disallowed include {header}")
        elif ".." in Path(header).parts or Path(header).is_absolute():
            errors.append(f"{relative}:{number}: include escapes its owning directory")
        elif library_header and delimiter == '"':
            errors.append(f"{relative}:{number}: project includes must start with ryx/")

    return errors


def main() -> int:
    paths = sorted(
        path
        for directory in ("include/ryx", "tests")
        for path in (ROOT / directory).rglob("*")
        if path.is_file() and path.suffix in LIMITS
    )
    errors = [error for path in paths for error in _check_file(path)]
    if errors or not paths:
        print("\n".join(errors or ["no C++ files checked"]), file=sys.stderr)
        return 1

    print(f"line limits and include boundaries pass ({len(paths)} C++ files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
