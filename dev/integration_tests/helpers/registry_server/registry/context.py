# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""A started server, usable as a context manager."""

from __future__ import annotations

from contextlib import AbstractContextManager
from dataclasses import dataclass
from pathlib import Path

from .state import stop_server


@dataclass
class RunningRegistry(AbstractContextManager["RunningRegistry"]):
    """A started server; `stop()` (or leaving the `with` block) stops it."""

    pid: int
    url: str
    tmp_dir: Path

    def stop(self, timeout: float | None = None) -> None:
        """Stops the server; `timeout` as in `stop_server()`."""
        stop_server(self.tmp_dir, timeout)

    def __exit__(self, *_: object) -> None:
        self.stop()
