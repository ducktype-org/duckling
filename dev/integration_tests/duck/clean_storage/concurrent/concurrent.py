# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
Starts several `duck clean-storage` processes at once and checks how they share the storage.

Usage: concurrent.py <same-venv-delete | different-venvs-delete | clean>
"""

import subprocess
import sys
from pathlib import Path

# Make ../../utilities.py import work
sys.path.append(str(Path(__file__).resolve().parents[2]))

from utilities import *

PROCESSES = 4


def run_concurrently(args_per_process: list[list[str]]) -> list[tuple[int, str]]:
    """Starts `duck clean-storage --global-storage <args>` for every entry at once."""
    processes = [
        subprocess.Popen(
            ["duck", "clean-storage", "--global-storage", *args], stderr=subprocess.PIPE, text=True
        )
        for args in args_per_process
    ]
    return [(process.wait(), process.stderr.read()) for process in processes]


def venvs() -> list[str]:
    return sorted(path.name for path in (default_duck_home() / "storage" / "venv").iterdir())


mode = sys.argv[1]

if mode == "same-venv-delete":
    # The first process removes the venv. The others either find nothing left to remove, or find
    # the venv locked while the first one is still removing it.
    results = run_concurrently([["--venv", "bar"]] * PROCESSES)
    failures = [stderr for code, stderr in results if code != 0]
    if len(failures) >= PROCESSES:
        print(f"every process failed: {failures}")
        sys.exit(1)
    for stderr in failures:
        assert_eq(stderr, "error: another synchronization operation is ongoing in venv `bar`\n")
    assert_eq(venvs(), ["foo", "old"])
elif mode == "different-venvs-delete":
    # Removing two different venvs must not block either of them.
    results = run_concurrently([["--venv", "bar"], ["--venv", "old"]])
    for code, stderr in results:
        assert_eq(code, 0, stderr)
    assert_eq(venvs(), ["foo"])
elif mode == "clean":
    # Cleaning waits for the other cleans, so exactly one process removes the old venv.
    results = run_concurrently([[]] * PROCESSES)
    removed = 0
    for code, stderr in results:
        assert_eq(code, 0, stderr)
        # A process that has to wait for another clean says so first.
        stderr = "".join(
            line
            for line in stderr.splitlines(keepends=True)
            if not line.startswith("info: waiting for file lock")
        )
        if "venv with id `old`" in stderr:
            removed += 1
            assert_eq(stderr, "info: successfully cleaned the storage\nRemoved 1 venv\n  venv with id `old`\n")
        else:
            assert_eq(stderr, "info: successfully cleaned the storage\nRemoved 0 venvs\n")
    assert_eq(removed, 1)
    assert_eq(venvs(), ["bar", "foo"])
else:
    print(f"unknown mode `{mode}`")
    sys.exit(1)
