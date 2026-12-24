#!/usr/bin/env python3
# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
Helpers for running DIT test cases inside a temporary directory.

The directory is taken from $DIT_TMP_DIR, which tests define with the
`Env` config key (see `new_tmp_dir` in the root testconfig.yaml).

All scratch space lives under a per-user root, `/tmp/dit-<user>` by
default and $DIT_TMP_ROOT when that is set. This script is the ONLY
place that rule is written down: the root testconfig.yaml asks it
(`new_tmp_dir` is `tmp_env.py new`, `tmp_root` is `$(tmp_env.py root)`)
rather than computing the same path a second time in shell.

Subcommands:
    new              -- create a fresh case directory under the root and
                        print it; this is what `new_tmp_dir` calls
    make [FILES...]  -- copy FILES (relative to the test's directory)
                        into the temporary directory, mirroring their
                        relative paths, and sweep stale directories
                        left over from past runs
    exec -- CMD...   -- run CMD (bash syntax) inside the temporary directory
    clean            -- stop the mock registry server of the temporary
                        directory, if one runs, and remove the directory
    sweep            -- only sweep stale directories of past runs
    root [--resolved]
                     -- print the root all temporary directories live
                        under; --resolved follows symlinks, which is the
                        form a case directory actually has
"""
import os
import pwd
import shutil
import sys
import tempfile
import time
from pathlib import Path

DEFAULT_TMP_ROOT_PREFIX = "/tmp/dit-"
STALE_AGE_SECONDS = 24 * 60 * 60


def fail(msg: str):
    print(f"tmp_env.py: {msg}", file=sys.stderr)
    sys.exit(1)


def current_user_name() -> str:
    """The current user's login name, the same answer `id -un` gives."""
    try:
        return pwd.getpwuid(os.getuid()).pw_name
    except (KeyError, OSError):
        # No passwd entry for us: the numeric id is still unique per user.
        return str(os.getuid())


def tmp_root() -> Path:
    """
    The root every scratch directory lives under. It is per-user, so two
    accounts on one machine never fight over the same directory: the first
    one to run the suite would own it and lock everybody else out.
    """
    override = os.environ.get("DIT_TMP_ROOT", "")
    if override:
        return Path(override)
    return Path(DEFAULT_TMP_ROOT_PREFIX + current_user_name())


TMP_ROOT = tmp_root()
# MacOS has a lot of weird symlinks.
# F.e. `/tmp` is a symlink to `/private/tmp`, and duck resolves paths, so I get a lot of mismatches on my local machine.
# Accepting the resolved root as well keeps those paths valid.
ALLOWED_TMP_ROOTS = list(dict.fromkeys([TMP_ROOT, TMP_ROOT.resolve()]))


def tmp_dir() -> Path:
    value = os.environ.get("DIT_TMP_DIR", "")
    if not value:
        fail("DIT_TMP_DIR is not set; define it with the `Env` config key")
    path = Path(value).resolve()
    is_under_valid_dir = any(root in path.parents for root in ALLOWED_TMP_ROOTS)
    if not is_under_valid_dir:
        valid_roots_string = " or ".join(str(x) for x in ALLOWED_TMP_ROOTS)
        fail(f"DIT_TMP_DIR ({value}) must live under {valid_roots_string}")
    return path


def sweep_stale():
    """
    Removes leftover directories of past runs. Directories of failed
    cases are intentionally kept around for debugging until they age out.
    """
    if not TMP_ROOT.exists():
        return
    now = time.time()
    for entry in TMP_ROOT.iterdir():
        try:
            if now - entry.stat().st_mtime > STALE_AGE_SECONDS:
                shutil.rmtree(entry, ignore_errors=True)
        except OSError:
            pass


def cmd_new():
    """
    Creates a fresh directory for one case and prints it. `new_tmp_dir` in
    the root testconfig.yaml is nothing but a call to this, so the root is
    resolved here and nowhere else. Symlinks are followed in the printed
    path: duck resolves the paths it is given, and on macOS `/tmp` is a
    symlink to `/private/tmp`.
    """
    TMP_ROOT.mkdir(parents=True, exist_ok=True)
    print(Path(tempfile.mkdtemp(prefix="case-", dir=TMP_ROOT)).resolve())


def cmd_make(files: list[str]):
    path = tmp_dir()
    path.mkdir(parents=True, exist_ok=True)
    sweep_stale()
    for name in files:
        source = Path(name)
        if source.is_absolute():
            fail(f"only paths relative to the test's directory can be copied: {name}")
        if not source.exists():
            fail(f"{source} does not exist")
        destination = path / source
        destination.parent.mkdir(parents=True, exist_ok=True)
        if source.is_dir():
            shutil.copytree(source, destination, dirs_exist_ok=True)
        else:
            shutil.copy2(source, destination)


def cmd_exec(argv: list[str]):
    if not argv:
        fail("no command given")
    path = tmp_dir()
    if not path.is_dir():
        fail(f"{path} does not exist; run `make` first")
    os.chdir(path)
    # The arguments are joined into one bash command line and re-parsed
    # by bash: `exec` forwards shell syntax, it does not exec an argv.
    os.execvp("/bin/bash", ["/bin/bash", "-c", " ".join(argv)])


def cmd_clean():
    path = tmp_dir()
    try:
        from registry_server import stop_server
    except ModuleNotFoundError:
        # No PyYAML: then no mock registry server can have been started either.
        pass
    else:
        stop_server(path)  # a no-op when none was started
    shutil.rmtree(path, ignore_errors=True)


def cmd_root(argv: list[str]):
    """
    Plain `root` prints the configured root, exactly as `$DIT_TMP_ROOT`
    or the default spells it. `root --resolved` follows symlinks first:
    that is the form a case directory really has, because `new` resolves
    it and on macOS `/tmp` is a symlink to `/private/tmp`. Compare a case
    directory against this one.
    """
    match argv:
        case []:
            print(TMP_ROOT)
        case ["--resolved"]:
            print(TMP_ROOT.resolve())
        case _:
            fail("usage: tmp_env.py root [--resolved]")


def main():
    if len(sys.argv) < 2:
        fail(
            "usage: tmp_env.py new | make [FILES...] | exec -- CMD..."
            " | clean | sweep | root [--resolved]"
        )
    match sys.argv[1]:
        case "new":
            cmd_new()
        case "make":
            cmd_make(sys.argv[2:])
        case "exec":
            args = sys.argv[2:]
            if args and args[0] == "--":
                args = args[1:]
            cmd_exec(args)
        case "clean":
            cmd_clean()
        case "sweep":
            sweep_stale()
        case "root":
            cmd_root(sys.argv[2:])
        case unknown:
            fail(f"unknown subcommand: {unknown}")


if __name__ == "__main__":
    main()
