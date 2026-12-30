#!/usr/bin/env python3
# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""Turns clang source-based coverage profiles into an lcov tracefile.

The profiles are merged into one .profdata. The objects of every instrumented source are taken
from compile_commands.json and grouped by CMake target. Each target gets its own `llvm-cov
export`, run in parallel, and the report is the union of the exports.

One export per target
---------------------
llvm-cov identifies a function by its name and the source files of its code. Within one call it
keeps the first record it loads for each such function and drops later ones without a warning,
even when they have a different body and their own counts in the profile.

One build can hold several bodies under one name when a source is compiled into several targets
with different preprocessor definitions. The VM is built that way: LibThreadVM_tc and
LibThreadVM_sc (and their tests) compile the same sources with USE_TAIL_CALLS and
USE_SWITCH_CASE. For example, makeLowInstruction in instruction.cpp returns a different
MicroInstruction in each. A single call over all binaries reports only the variant whose binary
it loaded first, so which lines are reported depends on the order of the inputs. Any other code
whose body depends on per-target definitions behaves the same.

All objects of one target are compiled with the same definitions, so no call sees two bodies of
one function. This needs every target to keep its definitions the same for all of its sources;
a definition set on single source files would bring the problem back inside one target.

Merging the exports
-------------------
The report is the union of the exports: its lines are the union of the lines any export reports,
and its covered lines are the union of the lines any export reports as covered. A line is covered
if any variant ran it, and the lines of every variant are in the report (the tail-call branch of
makeLowInstruction from LibThreadVM_tc, the switch-case one from LibThreadVM_sc). The result does
not depend on the order of the exports.

The counters are single-byte, so the counts in the tracefile are not execution counts: only
whether a count is zero matters. A line's count is non-zero exactly when some export covers it.

Why not one call
----------------
Giving every VM variant its own symbol names, for instance through a namespace chosen by the same
macro, would make one call correct for the VM, but not for other code that depends on target
definitions. One call is also slower. It loads its inputs in a single thread and decodes every
record before it drops the duplicates. Every test binary carries the records of all the
libraries it links, so one call decodes a library function once per binary that links it.
Objects hold each translation unit once, and the per-target calls run in parallel.

Objects also cover code that no binary links in: it is reported as not covered.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import time
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

LineCounts = dict[str, dict[int, int]]


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--llvm-profdata", required=True)
    parser.add_argument("--llvm-cov", required=True)
    parser.add_argument("--profile-dir", required=True, type=Path)
    parser.add_argument("--compile-commands", required=True, type=Path)
    parser.add_argument("--exclude", nargs="*", default=[])
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    parser.add_argument("-o", "--output", required=True, type=Path)
    return parser.parse_args()


def objects_by_target(compile_commands: Path) -> tuple[list[list[str]], int]:
    """Instrumented objects grouped by CMake target, largest group first, and the number of
    instrumented sources whose object is not built."""
    targets: dict[str, list[str]] = defaultdict(list)
    not_built = 0
    for entry in json.loads(compile_commands.read_text()):
        if "-fcoverage-mapping" not in entry["command"]:
            continue
        obj = Path(entry["directory"], entry["output"])
        if not obj.exists():
            not_built += 1
            continue
        # Objects of a target live under CMakeFiles/<target>.dir/.
        target = next((part for part in obj.parts if part.endswith(".dir")), str(obj.parent))
        targets[target].append(str(obj))
    return sorted(targets.values(), key=len, reverse=True), not_built


def ere_escape(text: str) -> str:
    """llvm-cov takes POSIX extended regexes, where Python's re.escape output is not valid."""
    return re.sub(r"([.^$|()\[\]*+?{}\\])", r"\\\1", text)


def export_lines(llvm_cov: str, profdata: Path, ignored: str, objects: list[str]) -> LineCounts:
    command = [
        llvm_cov,
        "export",
        "-format=lcov",
        "-skip-functions",
        # Profiles name the binaries they come from; with objects as input, llvm-cov would
        # otherwise look each one up on the servers in DEBUGINFOD_URLS.
        "-debuginfod=false",
        f"-instr-profile={profdata}",
        f"-ignore-filename-regex={ignored}",
        objects[0],
    ]
    for obj in objects[1:]:
        command += ["-object", obj]
    exported = subprocess.run(command, capture_output=True, text=True)
    if exported.returncode != 0:
        raise RuntimeError(f"llvm-cov export failed for {objects[0]}:\n{exported.stderr}")

    lines: LineCounts = defaultdict(dict)
    for record in exported.stdout.splitlines():
        if record.startswith("SF:"):
            counts = lines[record[3:]]
        elif record.startswith("DA:"):
            number, count = map(int, record[3:].split(",")[:2])
            counts[number] = max(counts.get(number, 0), count)
    return lines


def write_tracefile(lines: LineCounts, output: Path) -> None:
    """Writes the lcov tracefile. Sources that no longer exist are skipped with a warning: they
    come from objects that `coverage` does not rebuild (the mains of the tools, the examples), left
    over from a build of an earlier checkout."""
    with output.open("w") as tracefile:
        for path in sorted(lines):
            if not os.path.exists(path):
                print(f"Warning: skipping {path}: the file no longer exists", file=sys.stderr)
                continue
            # llvm-cov maps X-macro .def.hpp files one line past their end, which genhtml rejects.
            with open(path, "rb") as source:
                line_count = len(source.read().splitlines())
            counts = sorted((n, c) for n, c in lines[path].items() if n <= line_count)
            tracefile.write(f"SF:{path}\n")
            tracefile.writelines(f"DA:{number},{count}\n" for number, count in counts)
            tracefile.write(f"LF:{len(counts)}\nLH:{sum(c > 0 for _, c in counts)}\nend_of_record\n")


def main() -> int:
    args = parse_args()

    profiles = sorted(args.profile_dir.glob("*.profraw"))
    if not profiles:
        print(f"No profiles in {args.profile_dir}; run the tests first.", file=sys.stderr)
        return 1

    targets, not_built = objects_by_target(args.compile_commands)
    if not targets:
        print(f"No instrumented objects in {args.compile_commands}.", file=sys.stderr)
        return 1

    profdata = args.output.with_suffix(".profdata")
    started = time.monotonic()
    subprocess.run(
        [
            args.llvm_profdata,
            "merge",
            "-sparse",
            f"--num-threads={args.jobs}",
            "-o",
            str(profdata),
            *map(str, profiles),
        ],
        check=True,
    )
    print(f"Merged {len(profiles)} profiles in {time.monotonic() - started:.1f}s")

    ignored = "|".join([r"^/usr/", r"^/opt/", *(ere_escape(p) for p in args.exclude)])
    started = time.monotonic()
    merged: LineCounts = defaultdict(dict)
    with ThreadPoolExecutor(args.jobs) as pool:
        exports = [pool.submit(export_lines, args.llvm_cov, profdata, ignored, t) for t in targets]
        for export in exports:
            for path, counts in export.result().items():
                merged_counts = merged[path]
                for number, count in counts.items():
                    merged_counts[number] = max(merged_counts.get(number, 0), count)
    objects = sum(map(len, targets))
    print(
        f"Exported {objects} objects of {len(targets)} targets in {time.monotonic() - started:.1f}s"
        f" ({not_built} instrumented sources not built)"
    )

    write_tracefile(merged, args.output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
