# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""`$DIT_TMP_DIR` and the state a running server leaves in it."""

from __future__ import annotations

import os
from dataclasses import dataclass
from pathlib import Path

from ..errors import RegistryServerError
from ..process import is_alive, stop_pid

# Directory inside $DIT_TMP_DIR with the server's pid, URL, stop timeout and log.
STATE_DIR_NAME = ".registry_server"
# How long a stop waits for the server to exit after SIGTERM before it kills it.
DEFAULT_STOP_TIMEOUT_SECONDS = 5.0


def dit_tmp_dir(must_exist: bool = True) -> Path:
    """The case's tmp dir. Raises when `$DIT_TMP_DIR` is unset (or missing, with `must_exist`)."""
    value = os.environ.get("DIT_TMP_DIR", "")
    if not value:
        raise RegistryServerError(
            "DIT_TMP_DIR is not set; define it with the `Env` config key"
            " (`DIT_TMP_DIR: \"@{new_tmp_dir}\"`)"
        )
    path = Path(value).resolve()
    if must_exist and not path.is_dir():
        raise RegistryServerError(f"DIT_TMP_DIR ({value}) is not a directory")
    return path


@dataclass(frozen=True)
class StateFiles:
    """The files of `STATE_DIR_NAME` in one tmp dir."""

    root: Path

    @classmethod
    def of(cls, tmp_dir: Path) -> StateFiles:
        return cls(tmp_dir / STATE_DIR_NAME)

    @property
    def pid(self) -> Path:
        return self.root / "pid"

    @property
    def url(self) -> Path:
        return self.root / "url"

    @property
    def stop_timeout(self) -> Path:
        return self.root / "stop_timeout"

    @property
    def log(self) -> Path:
        return self.root / "server.log"

    def read_pid(self) -> int | None:
        try:
            return int(self.pid.read_text().strip())
        except (OSError, ValueError):
            return None

    def read_stop_timeout(self) -> float:
        """The stop timeout the server was started with, or the default."""
        try:
            return float(self.stop_timeout.read_text().strip())
        except (OSError, ValueError):
            return DEFAULT_STOP_TIMEOUT_SECONDS


def stop_server(tmp_dir: Path | None = None, timeout: float | None = None) -> bool:
    """
    Stops the server of `tmp_dir` (default: `$DIT_TMP_DIR`) and waits until
    its port is free. After `timeout` seconds (default: the one it was
    started with) it is killed. Returns whether a server was running.
    """
    state = StateFiles.of(tmp_dir or dit_tmp_dir(must_exist=False))
    pid = state.read_pid()
    if pid is None:
        return False
    was_running = is_alive(pid)
    if was_running:
        stop_pid(pid, state.read_stop_timeout() if timeout is None else timeout)
    state.pid.unlink(missing_ok=True)
    return was_running


def server_url(tmp_dir: Path | None = None) -> str:
    """URL of the server started for `tmp_dir` (default: `$DIT_TMP_DIR`)."""
    state = StateFiles.of(tmp_dir or dit_tmp_dir())
    try:
        return state.url.read_text().strip()
    except OSError:
        raise RegistryServerError(f"no registry server was started in {state.root.parent}")
