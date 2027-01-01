# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
Compile a package scenario twice on the same artifacts directory and run the result.

The scenario directory has two subdirectories, `step1` and `step2`, each with a full
`manifest.json` (and the sources it needs). `step1` is copied into the work directory, compiled
and its `app_exe.dbc` is run - its exit code must be `--step1-exit`, so the second step really
starts from a successful build. With `--step1-error-regex`, the `step1` compilation must fail
instead, with an error output matching the regex. Then `step2` is copied over it (sources missing
from `step2` are kept) and compiled incrementally, reusing the artifacts of `step1`.

The exit code of the script is the exit code of the `step2` program, or of `duckc` when the
`step2` compilation fails (its output is forwarded). A problem with `step1`, including a panic of
`duckc`, exits with 100, and a panic of `duckc` in `step2` exits with 101.

With `--step2-recompiled`, the modules compiled in `step2` (all the other ones are loaded from the
artifacts) must be exactly the given ones, otherwise the script exits with 102.

Usage:
    run_steps.py --duckc PATH --vm PATH --scenario DIR --work DIR
                 --step1-flags FLAGS --step2-flags FLAGS
                 (--step1-exit N | --step1-error-regex REGEX)
                 [--step2-recompiled "MODULE ..."]
"""

from __future__ import annotations

import argparse
import re
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

STEP1_FAILED = 100
STEP2_PANICKED = 101
STEP2_WRONG_RECOMPILED = 102
COMPILER_PANIC = "Panic occurred"


def compile_step(duckc: str, work: Path, flags: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [duckc, "compile_packages", "manifest.json", *shlex.split(flags), "-a", "build"],
        cwd=work,
        capture_output=True,
        text=True,
    )


def panicked(step: subprocess.CompletedProcess) -> bool:
    """Whether duckc panicked. An expected compilation error must not hide a panic."""
    return COMPILER_PANIC in step.stderr


def recompiled_modules(step: subprocess.CompletedProcess) -> set[str]:
    return set(re.findall(r"Compiling (\S+) \(\w+\): Recompiling", step.stdout + step.stderr))


def run_app(vm: str, work: Path) -> int:
    return subprocess.run([vm, "run", "build/app_exe.dbc"], cwd=work).returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[1])
    parser.add_argument("--duckc", required=True)
    parser.add_argument("--vm", required=True)
    parser.add_argument("--scenario", required=True, type=Path)
    parser.add_argument("--work", required=True, type=Path)
    parser.add_argument("--step1-flags", default="")
    parser.add_argument("--step2-flags", default="")
    parser.add_argument("--step1-exit", default="")
    parser.add_argument("--step1-error-regex", default="")
    parser.add_argument("--step2-recompiled", default="")
    args = parser.parse_args()
    if bool(args.step1_exit) == bool(args.step1_error_regex):
        parser.error("exactly one of --step1-exit and --step1-error-regex has to be given")

    shutil.rmtree(args.work, ignore_errors=True)
    shutil.copytree(args.scenario / "step1", args.work)
    # duckc requires the artifacts directory to exist when it is under the temporary directory.
    (args.work / "build").mkdir()

    step1 = compile_step(args.duckc, args.work, args.step1_flags)
    if panicked(step1):
        sys.stderr.write(f"step1 compilation panicked:\n{step1.stdout}{step1.stderr}")
        return STEP1_FAILED
    if args.step1_error_regex:
        if step1.returncode == 0 or not re.search(args.step1_error_regex, step1.stderr):
            sys.stderr.write(
                f"step1 compilation was expected to fail with an error matching "
                f"{args.step1_error_regex!r}:\n{step1.stdout}{step1.stderr}"
            )
            return STEP1_FAILED
    elif step1.returncode != 0:
        sys.stderr.write(f"step1 compilation failed:\n{step1.stdout}{step1.stderr}")
        return STEP1_FAILED
    elif (step1_exit := run_app(args.vm, args.work)) != int(args.step1_exit):
        sys.stderr.write(f"step1 program exited with {step1_exit}, expected {args.step1_exit}\n")
        return STEP1_FAILED

    shutil.copytree(args.scenario / "step2", args.work, dirs_exist_ok=True)

    step2 = compile_step(args.duckc, args.work, args.step2_flags)
    if panicked(step2):
        sys.stderr.write(f"step2 compilation panicked:\n{step2.stdout}{step2.stderr}")
        return STEP2_PANICKED
    if step2.returncode != 0:
        sys.stdout.write(step2.stdout)
        sys.stderr.write(step2.stderr)
        return step2.returncode
    if args.step2_recompiled:
        recompiled = recompiled_modules(step2)
        if recompiled != set(args.step2_recompiled.split()):
            sys.stderr.write(
                f"step2 recompiled {sorted(recompiled)}, expected {args.step2_recompiled!r}\n"
            )
            return STEP2_WRONG_RECOMPILED
    return run_app(args.vm, args.work)


if __name__ == "__main__":
    sys.exit(main())
