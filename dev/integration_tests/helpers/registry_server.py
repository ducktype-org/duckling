#!/usr/bin/env python3
# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
An in-memory mock of a package registry, for DIT integration tests.

A test describes the registry in a `server.py` next to its testconfig.yaml,
much like the `check.py` scripts, and starts it in `PreCase`:

    import sys
    from pathlib import Path

    # Make `import registry_server` work; adjust the number of `..` to the depth.
    sys.path.append(str(Path(__file__).resolve().parents[2] / "helpers"))

    from registry_server import Registry

    registry = Registry()
    registry.package("a", "1.0.0")
    registry.package("a", "2.0.0").feature("fast")
    registry.package("b", "1.0.0").dependency("a", "2.0.0", features=["fast"])
    registry.main()          # `python3 server.py` starts it, `... stop` stops it

Starting the server needs `$DIT_TMP_DIR` (an exception is raised without
it). It listens on a free port of 127.0.0.1 and points
`network.default-registry-url` in `$DIT_TMP_DIR/.duck/config.yaml` at itself,
so every `duck` run inside the tmp dir uses it. The server runs in a detached
background process, so `PreCase` returns as soon as it listens. It stops:
  - on `python3 server.py stop` or `registry_server.py stop` (e.g. in PostCase),
  - by itself once `$DIT_TMP_DIR` is removed (`@{cleanup_tmp_env}`),
  - by itself once its lifetime (`Registry(lifetime=...)`) runs out, so a
    failed case, whose PostCase never runs, cannot keep a port busy forever.
`Registry.start()` also works as a context manager in a single script.

Packages live in memory only. The HTTP API is a list of `Endpoint`s, so an
endpoint is changed or added in one place; only the metadata endpoints exist
for now. Files added with `Package.file()` are kept in memory but not served
yet.

Command line (no package definitions needed):
    registry_server.py stop  -- stop the server of $DIT_TMP_DIR, if any
    registry_server.py url   -- print the URL of the server of $DIT_TMP_DIR
"""

from __future__ import annotations

import copy
import json
import os
import signal
import socketserver
import sys
import threading
import time
from abc import ABC, abstractmethod
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path, PurePosixPath
from typing import Any, ClassVar, Iterable, Mapping, Sequence
from urllib.parse import parse_qs, unquote, urlsplit

import yaml

HOST = "127.0.0.1"
# Longer than the default case TimeOut, so a running case never loses its
# server, but short enough that a leaked one does not linger.
DEFAULT_LIFETIME_SECONDS = 10 * 60
# Directory inside $DIT_TMP_DIR with the server's pid, URL and log.
STATE_DIR_NAME = ".registry_server"
STOP_TIMEOUT_SECONDS = 5.0
WATCHDOG_INTERVAL_SECONDS = 0.2

# In a raw manifest (`Package.manifest()`), this text is replaced by the URL
# of the running server, which is not known before the server starts.
REGISTRY_URL_PLACEHOLDER = "@{registry_url}"


class RegistryServerError(Exception):
    """A mock registry could not be set up, started or stopped."""


# ---------------------------------------------------------------------------
# $DIT_TMP_DIR and the state the server leaves in it
# ---------------------------------------------------------------------------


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
class _StateFiles:
    root: Path

    @classmethod
    def of(cls, tmp_dir: Path) -> _StateFiles:
        return cls(tmp_dir / STATE_DIR_NAME)

    @property
    def pid(self) -> Path:
        return self.root / "pid"

    @property
    def url(self) -> Path:
        return self.root / "url"

    @property
    def log(self) -> Path:
        return self.root / "server.log"

    def read_pid(self) -> int | None:
        try:
            return int(self.pid.read_text().strip())
        except (OSError, ValueError):
            return None


def duck_config_path(tmp_dir: Path) -> Path:
    """The duck config every `duck` run inside `tmp_dir` reads."""
    return tmp_dir / ".duck" / "config.yaml"


def set_registry_url(tmp_dir: Path, url: str) -> None:
    """Sets `network.default-registry-url`, keeping the rest of the config."""
    path = duck_config_path(tmp_dir)
    config: Any = {}
    if path.exists():
        config = yaml.safe_load(path.read_text()) or {}
    if not isinstance(config, dict):
        raise RegistryServerError(f"{path} is not a YAML mapping")
    network = config.setdefault("network", {})
    if not isinstance(network, dict):
        raise RegistryServerError(f"`network` in {path} is not a YAML mapping")
    network["default-registry-url"] = url
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(yaml.safe_dump(config, sort_keys=False))


def _is_alive(pid: int) -> bool:
    # Our own child stays a zombie (and "alive" for kill(0)) until reaped.
    try:
        reaped, _ = os.waitpid(pid, os.WNOHANG)
        if reaped == pid:
            return False
    except ChildProcessError:
        pass
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def _stop_pid(pid: int) -> None:
    try:
        os.kill(pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    deadline = time.monotonic() + STOP_TIMEOUT_SECONDS
    while time.monotonic() < deadline:
        if not _is_alive(pid):
            return
        time.sleep(0.02)
    try:
        os.kill(pid, signal.SIGKILL)
    except ProcessLookupError:
        return
    while _is_alive(pid):
        time.sleep(0.02)


def stop_server(tmp_dir: Path | None = None) -> bool:
    """
    Stops the server of `tmp_dir` (default: `$DIT_TMP_DIR`) and waits until
    its port is free. Returns whether a server was running.
    """
    state = _StateFiles.of(tmp_dir or dit_tmp_dir(must_exist=False))
    pid = state.read_pid()
    if pid is None:
        return False
    was_running = _is_alive(pid)
    if was_running:
        _stop_pid(pid)
    state.pid.unlink(missing_ok=True)
    return was_running


def server_url(tmp_dir: Path | None = None) -> str:
    """URL of the server started for `tmp_dir` (default: `$DIT_TMP_DIR`)."""
    state = _StateFiles.of(tmp_dir or dit_tmp_dir())
    try:
        return state.url.read_text().strip()
    except OSError:
        raise RegistryServerError(f"no registry server was started in {state.root.parent}")


# ---------------------------------------------------------------------------
# Packages
# ---------------------------------------------------------------------------


def _kebab(name: str) -> str:
    return name.replace("_", "-")


def _versions(versions: str | Iterable[str]) -> list[str]:
    return [versions] if isinstance(versions, str) else list(versions)


def _replace_placeholder(value: Any, url: str) -> Any:
    if isinstance(value, str):
        return value.replace(REGISTRY_URL_PLACEHOLDER, url)
    if isinstance(value, list):
        return [_replace_placeholder(item, url) for item in value]
    if isinstance(value, dict):
        return {key: _replace_placeholder(item, url) for key, item in value.items()}
    return value


@dataclass
class Package:
    """
    One version of a package, built step by step; every setter returns the
    package, so calls chain. The registry manifest is generated from these
    fields, unless `manifest()` replaced it with a raw one.
    """

    name: str
    version: str
    authors: list[str] = field(default_factory=lambda: ["Duckling"])
    license: str = "MIT"
    description: str = ""
    external_libs: list[str] = field(default_factory=list)
    external_lib_paths: list[str] = field(default_factory=list)
    dependencies: list[dict[str, Any]] = field(default_factory=list)
    features: dict[str, list[str]] = field(default_factory=dict)
    profiles: dict[str, dict[str, Any]] = field(default_factory=dict)
    # Relative path -> content. Kept for serving package sources later.
    files: dict[PurePosixPath, str] = field(default_factory=dict)
    raw_manifest: dict[str, Any] | None = None

    def metadata(self, **fields: Any) -> Package:
        """Sets metadata fields: `authors`, `license`, `description`, `external_libs`, ..."""
        for key, value in fields.items():
            if key not in ("authors", "license", "description", "external_libs",
                           "external_lib_paths"):
                raise RegistryServerError(f"unknown metadata field `{key}`")
            setattr(self, key, value)
        return self

    def dependency(
        self,
        name: str,
        versions: str | Iterable[str],
        *,
        registry: str | None = None,
        git: str | None = None,
        commit: str | None = None,
        tag: str | None = None,
        branch: str | None = None,
        features: Iterable[str | tuple[str, Sequence[str]]] = (),
        pinned: bool = False,
        package_features: Sequence[str] | None = None,
        alias: str | None = None,
    ) -> Package:
        """
        Adds a dependency, as the registry sends it: `versions` are the exact
        versions it may resolve to. The source is this registry unless
        `registry` (another URL) or `git` is given. A feature is a name, or a
        `(name, package_features)` pair enabled only with those features of
        this package; `package_features` does the same for the dependency.
        """
        if registry is not None and git is not None:
            raise RegistryServerError(f"dependency `{name}`: pass `registry` or `git`, not both")
        if git is not None:
            source = {"type": "git", "git-url": git, "commit": commit, "tag": tag,
                      "branch": branch}
        else:
            if commit or tag or branch:
                raise RegistryServerError(f"dependency `{name}`: commit/tag/branch need `git`")
            source = {"type": "registry",
                      "registry-url": registry if registry is not None
                      else REGISTRY_URL_PLACEHOLDER}
        dependency_features: list[Any] = []
        for feature in features:
            if isinstance(feature, str):
                dependency_features.append(feature)
            else:
                feature_name, conditions = feature
                dependency_features.append(
                    {feature_name: {"package-features": list(conditions)}})
        self.dependencies.append({
            "name": name,
            "version": _versions(versions),
            "source": {"inner": source},
            "kind": "normal",
            "features": dependency_features,
            "pinned": pinned,
            "conditions": {
                "package-features": None if package_features is None else list(package_features)
            },
            "alias": alias,
        })
        return self

    def feature(self, name: str, *implies: str) -> Package:
        """Adds a feature of this package, enabling the `implies` features too."""
        self.features[name] = list(implies)
        return self

    def profile(self, name: str, **settings: Any) -> Package:
        """Adds a profile; `opt_level="zero"` is sent as `opt-level: zero`."""
        self.profiles[name] = {_kebab(key): value for key, value in settings.items()}
        return self

    def file(self, path: str, content: str) -> Package:
        """Uploads a file at `path`, relative to the package root (not served yet)."""
        relative = PurePosixPath(path)
        if relative.is_absolute() or ".." in relative.parts or not relative.parts:
            raise RegistryServerError(f"package files need a relative path, got `{path}`")
        self.files[relative] = content
        return self

    def manifest(self, manifest: Mapping[str, Any] | str) -> Package:
        """
        Replaces the generated manifest with a raw one: a JSON string or the
        Python object for it. `REGISTRY_URL_PLACEHOLDER` in its strings becomes
        the server's URL.
        """
        loaded = json.loads(manifest) if isinstance(manifest, str) else copy.deepcopy(
            dict(manifest))
        if not isinstance(loaded, dict):
            raise RegistryServerError(f"the manifest of {self.name} {self.version} is not an object")
        self.raw_manifest = loaded
        return self

    def to_manifest(self, registry_url: str) -> dict[str, Any]:
        """The registry manifest (JSON object) of this package."""
        if self.raw_manifest is not None:
            return _replace_placeholder(self.raw_manifest, registry_url)
        manifest = {
            "metadata": {
                "version": self.version,
                "authors": list(self.authors),
                "license": self.license,
                "name": self.name,
                "description": self.description,
                "external-libs": list(self.external_libs),
                "external-lib-paths": list(self.external_lib_paths),
            },
            "dependencies": self.dependencies,
            "features": self.features,
            "profiles": self.profiles,
        }
        return _replace_placeholder(manifest, registry_url)


# ---------------------------------------------------------------------------
# Endpoints
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class Request:
    """A request routed to an endpoint; `params` are the `{...}` path segments."""

    method: str
    path: str
    params: dict[str, str]
    query: dict[str, list[str]]
    body: bytes
    registry_url: str


@dataclass(frozen=True)
class Response:
    status: int
    body: bytes = b""
    content_type: str = "application/json"

    @staticmethod
    def json(value: Any, status: int = 200) -> Response:
        return Response(status, json.dumps(value).encode())

    @staticmethod
    def not_found(message: str) -> Response:
        return Response.json({"error": message}, status=404)


class Endpoint(ABC):
    """
    One route of the registry API. `path` is a template: a `{name}` segment
    matches one path segment and is passed in `Request.params`.
    """

    method: ClassVar[str]
    path: ClassVar[str]

    @abstractmethod
    def handle(self, request: Request, registry: Registry) -> Response:
        ...

    def match(self, method: str, path: str) -> dict[str, str] | None:
        if method != self.method:
            return None
        expected = self.path.strip("/").split("/")
        actual = path.strip("/").split("/")
        if len(expected) != len(actual):
            return None
        params = {}
        for pattern, segment in zip(expected, actual):
            if pattern.startswith("{") and pattern.endswith("}"):
                params[pattern[1:-1]] = unquote(segment)
            elif pattern != segment:
                return None
        return params


class MultiMetadataEndpoint(Endpoint):
    """GET /packages/{name}: the manifests of every version of a package."""

    method = "GET"
    path = "/packages/{name}"

    def handle(self, request: Request, registry: Registry) -> Response:
        versions = registry.packages.get(request.params["name"])
        if not versions:
            return Response.not_found(f"no package `{request.params['name']}`")
        return Response.json({
            "packages_metadata": [
                package.to_manifest(request.registry_url) for package in versions.values()
            ]
        })


class ExactMetadataEndpoint(Endpoint):
    """GET /packages/{name}/{version}: the manifest of one version."""

    method = "GET"
    path = "/packages/{name}/{version}"

    def handle(self, request: Request, registry: Registry) -> Response:
        name, version = request.params["name"], request.params["version"]
        package = registry.packages.get(name, {}).get(version)
        if package is None:
            return Response.not_found(f"no package `{name}` in version `{version}`")
        return Response.json(package.to_manifest(request.registry_url))


METADATA_ENDPOINTS: tuple[Endpoint, ...] = (MultiMetadataEndpoint(), ExactMetadataEndpoint())


# ---------------------------------------------------------------------------
# Registry and server
# ---------------------------------------------------------------------------


class _HttpServer(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, registry: Registry):
        self.registry = registry
        super().__init__((HOST, 0), _RequestHandler)

    def server_bind(self) -> None:
        # `HTTPServer.server_bind` also does a reverse DNS lookup (getfqdn),
        # which can stall startup for seconds; the name is never used here.
        socketserver.TCPServer.server_bind(self)
        self.server_name = HOST
        self.server_port = self.server_address[1]

    @property
    def url(self) -> str:
        return f"http://{HOST}:{self.server_address[1]}"


class _RequestHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server: _HttpServer

    def _dispatch(self) -> None:
        url = urlsplit(self.path)
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else b""
        response = self.server.registry.dispatch(
            self.command, url.path, parse_qs(url.query), body, self.server.url)
        self.send_response(response.status)
        self.send_header("Content-Type", response.content_type)
        self.send_header("Content-Length", str(len(response.body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(response.body)

    do_GET = do_POST = do_PUT = do_DELETE = do_HEAD = _dispatch


@dataclass
class RunningRegistry:
    """A started server; `stop()` (or leaving the `with` block) stops it."""

    pid: int
    url: str
    tmp_dir: Path

    def stop(self) -> None:
        stop_server(self.tmp_dir)

    def __enter__(self) -> RunningRegistry:
        return self

    def __exit__(self, *_: object) -> None:
        self.stop()


class Registry:
    """The packages of the mock registry, and the endpoints serving them."""

    def __init__(
        self,
        endpoints: Iterable[Endpoint] = METADATA_ENDPOINTS,
        lifetime: float = DEFAULT_LIFETIME_SECONDS,
    ):
        self.endpoints = list(endpoints)
        self.lifetime = lifetime
        # name -> version -> package, in the order they were added.
        self.packages: dict[str, dict[str, Package]] = {}

    def package(self, name: str, version: str) -> Package:
        """Adds an (empty) package version and returns it for building."""
        return self.add(Package(name, version))

    def add(self, package: Package) -> Package:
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
        state = _StateFiles.of(tmp_dir)
        pid = state.read_pid()
        if pid is not None and _is_alive(pid):
            raise RegistryServerError(f"a registry server already runs for {tmp_dir} (pid {pid})")
        state.root.mkdir(parents=True, exist_ok=True)

        # Bound and listening before the fork: connections queue up even
        # before the child serves, so the caller never races the startup.
        server = _HttpServer(self)
        sys.stdout.flush()
        sys.stderr.flush()
        pid = os.fork()
        if pid == 0:
            self._serve_in_child(server, tmp_dir, state)
        server.server_close()
        state.pid.write_text(f"{pid}\n")
        state.url.write_text(f"{server.url}\n")
        set_registry_url(tmp_dir, server.url)
        return RunningRegistry(pid, server.url, tmp_dir)

    def _serve_in_child(self, server: _HttpServer, tmp_dir: Path, state: _StateFiles) -> None:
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
        """The command line of a `server.py`: `start` (the default) or `stop`."""
        args = list(sys.argv[1:] if argv is None else argv)
        match args:
            case [] | ["start"]:
                self.start()
            case ["stop"]:
                stop_server()
            case _:
                raise SystemExit(f"usage: {sys.argv[0]} [start | stop]")


def main() -> None:
    match sys.argv[1:]:
        case ["stop"]:
            stop_server()
        case ["url"]:
            print(server_url())
        case _:
            raise SystemExit("usage: registry_server.py stop | url")


if __name__ == "__main__":
    main()
