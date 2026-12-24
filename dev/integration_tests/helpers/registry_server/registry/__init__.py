# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""The packages of a mock registry, and starting and stopping its server."""

from __future__ import annotations

import argparse
import os
import signal
import sys
import threading
import time
from pathlib import Path
from typing import Any, Iterable, Mapping, Sequence

from ..builder import Package
from ..duck import set_registry_url
from ..errors import RegistryServerError
from ..process import is_alive
from ..server import HttpServer
from ..server.endpoints import METADATA_ENDPOINTS, Endpoint, Request, Response
from .context import RunningRegistry
from .state import DEFAULT_STOP_TIMEOUT_SECONDS, StateFiles, dit_tmp_dir, stop_server

# Longer than the default case TimeOut, so a running case never loses its
# server, but short enough that a leaked one does not linger.
DEFAULT_LIFETIME_SECONDS = 10 * 60
WATCHDOG_INTERVAL_SECONDS = 0.2


def positive_seconds(value: str) -> float:
    """An `argparse` type: a number of seconds greater than zero."""
    try:
        seconds = float(value)
    except ValueError:
        raise argparse.ArgumentTypeError(f"not a number of seconds: {value!r}")
    if seconds <= 0:
        raise argparse.ArgumentTypeError(f"must be greater than 0, got {value}")
    return seconds


class Registry:
    """The packages of the mock registry, and the endpoints serving them."""

    def __init__(
        self,
        endpoints: Iterable[Endpoint] = METADATA_ENDPOINTS,
        lifetime: float = DEFAULT_LIFETIME_SECONDS,
        stop_timeout: float = DEFAULT_STOP_TIMEOUT_SECONDS,
    ):
        self.endpoints = list(endpoints)
        # Seconds after which the started server stops by itself.
        self.lifetime = lifetime
        # Seconds a stop waits after SIGTERM before it kills the server.
        self.stop_timeout = stop_timeout
        # name -> version -> package, in the order they were added.
        self.packages: dict[str, dict[str, Package]] = {}

    def package(self, name_or_manifest: str | Mapping[str, Any],
                version: str | None = None) -> Package:
        """
        Adds a package version and returns it for building. Either
        `package(name, version)`, an empty package, or `package(manifest)`, a
        package whose manifest names it in `metadata.name`/`version`.
        """
        if version is None:
            return self.add(Package.from_manifest(name_or_manifest))
        if not isinstance(name_or_manifest, str):
            raise RegistryServerError("`package(name, version)` needs the name as a string")
        return self.add(Package(name_or_manifest, version))

    def add(self, package: Package) -> Package:
        """Adds a built package; a name and version can be added only once."""
        versions = self.packages.setdefault(package.name, {})
        if package.version in versions:
            raise RegistryServerError(f"package {package.name} {package.version} added twice")
        versions[package.version] = package
        return package

    def dispatch(
        self,
        method: str,
        path: str,
        query: dict[str, list[str]],
        body: bytes,
        registry_url: str,
    ) -> Response:
        """Hands a request to the first endpoint that matches it; 404 when none does."""
        for endpoint in self.endpoints:
            params = endpoint.match(method, path)
            if params is not None:
                request = Request(method, path, params, query, body, registry_url)
                return endpoint.handle(request, self)
        return Response.not_found(f"no endpoint for {method} {path}")

    def start(self) -> RunningRegistry:
        """
        Starts serving in a detached background process and returns once the
        port listens. Points `$DIT_TMP_DIR/.duck/config.yaml` at the server.
        """
        tmp_dir = dit_tmp_dir()
        state = StateFiles.of(tmp_dir)
        pid = state.read_pid()
        if pid is not None and is_alive(pid):
            raise RegistryServerError(f"a registry server already runs for {tmp_dir} (pid {pid})")
        state.root.mkdir(parents=True, exist_ok=True)

        # Bound and listening before the fork: connections queue up even
        # before the child serves, so the caller never races the startup.
        server = HttpServer(self)
        sys.stdout.flush()
        sys.stderr.flush()
        pid = os.fork()
        if pid == 0:
            self._serve_in_child(server, tmp_dir, state)
        server.server_close()
        state.pid.write_text(f"{pid}\n")
        state.url.write_text(f"{server.url}\n")
        state.stop_timeout.write_text(f"{self.stop_timeout}\n")
        set_registry_url(tmp_dir, server.url)
        return RunningRegistry(pid, server.url, tmp_dir)

    def _serve_in_child(self, server: HttpServer, tmp_dir: Path, state: StateFiles) -> None:
        try:
            # Own session, no inherited stdio: the command that started us
            # must not wait for our pipes, nor kill us with its process group.
            os.setsid()
            with open(os.devnull, "rb") as devnull, open(state.log, "ab") as log:
                os.dup2(devnull.fileno(), 0)
                os.dup2(log.fileno(), 1)
                os.dup2(log.fileno(), 2)

            stopping = threading.Event()

            def shut_down() -> None:
                if not stopping.is_set():
                    stopping.set()
                    threading.Thread(target=server.shutdown, daemon=True).start()

            signal.signal(signal.SIGTERM, lambda *_: shut_down())
            signal.signal(signal.SIGINT, lambda *_: shut_down())
            deadline = time.monotonic() + self.lifetime

            def watchdog() -> None:
                while not stopping.wait(WATCHDOG_INTERVAL_SECONDS):
                    if not tmp_dir.is_dir():
                        print("DIT_TMP_DIR is gone, stopping", file=sys.stderr)
                        shut_down()
                    elif time.monotonic() > deadline:
                        print(f"lifetime of {self.lifetime} s is over, stopping", file=sys.stderr)
                        shut_down()

            threading.Thread(target=watchdog, daemon=True).start()
            print(f"serving {server.url} (pid {os.getpid()})", file=sys.stderr)
            server.serve_forever(poll_interval=WATCHDOG_INTERVAL_SECONDS)
            server.server_close()
            if state.read_pid() == os.getpid():
                state.pid.unlink(missing_ok=True)
        finally:
            os._exit(0)

    def main(self, argv: Sequence[str] | None = None) -> None:
        """
        The command line of a `server.py`: `[start] [--lifetime S]
        [--stop-timeout S]` or `stop [--stop-timeout S]`. An option given
        there replaces the value passed to the constructor.
        """
        parser = argparse.ArgumentParser(description="Starts or stops this mock registry.")
        parser.add_argument("command", nargs="?", choices=("start", "stop"), default="start")
        parser.add_argument("--lifetime", type=positive_seconds,
                            help=f"seconds until the server stops by itself (start only;"
                                 f" default: {self.lifetime})")
        parser.add_argument("--stop-timeout", type=positive_seconds,
                            help=f"seconds a stop waits before it kills the server"
                                 f" (default: {self.stop_timeout} for start, the started"
                                 f" server's own for stop)")
        args = parser.parse_args(sys.argv[1:] if argv is None else argv)
        if args.command == "stop":
            if args.lifetime is not None:
                parser.error("--lifetime only applies to start")
            stop_server(timeout=args.stop_timeout)
            return
        if args.lifetime is not None:
            self.lifetime = args.lifetime
        if args.stop_timeout is not None:
            self.stop_timeout = args.stop_timeout
        self.start()


__all__ = [
    "DEFAULT_LIFETIME_SECONDS",
    "Registry",
    "RunningRegistry",
    "positive_seconds",
]
