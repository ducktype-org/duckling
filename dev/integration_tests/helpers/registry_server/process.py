# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""Waiting for and stopping processes that are not necessarily our children."""

from __future__ import annotations

import os
import select
import signal
import time

# How often the fallback without a pidfd (not Linux) checks the process.
POLL_INTERVAL_SECONDS = 0.02


def is_alive(pid: int) -> bool:
    """
    Whether a process `pid` exists. An exited child that is not reaped yet (a
    zombie) still exists; `wait_for_exit` reaps it.
    """
    try:
        # Signal 0 is never delivered: kill() only checks that `pid` exists.
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True  # exists, but belongs to another user
    return True


def _reap(pid: int) -> bool:
    """Reaps `pid` if it is our exited child. Returns whether it was reaped."""
    try:
        reaped, _ = os.waitpid(pid, os.WNOHANG)
    except ChildProcessError:
        return False  # not our child
    return reaped == pid


def wait_for_exit(pid: int, timeout: float | None) -> bool:
    """
    Waits until process `pid` exits, at most `timeout` seconds (`None`: no
    limit), and reaps it if it is our child. Returns whether it exited.
    """
    try:
        # Readable once the process exits; works for any process, not only children.
        pidfd = os.pidfd_open(pid)
    except ProcessLookupError:
        return True
    except (AttributeError, OSError):
        deadline = None if timeout is None else time.monotonic() + timeout
        while not _reap(pid) and is_alive(pid):
            if deadline is not None and time.monotonic() >= deadline:
                return False
            time.sleep(POLL_INTERVAL_SECONDS)
        return True
    try:
        readable, _, _ = select.select([pidfd], [], [], timeout)
    finally:
        os.close(pidfd)
    if not readable:
        return False
    _reap(pid)
    return True


def stop_pid(pid: int, timeout: float) -> None:
    """Sends SIGTERM, then SIGKILL if `pid` still runs after `timeout` seconds."""
    try:
        os.kill(pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    if wait_for_exit(pid, timeout):
        return
    try:
        os.kill(pid, signal.SIGKILL)
    except ProcessLookupError:
        return
    wait_for_exit(pid, None)
