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
    registry.package("a", "2.0.0").manifest('''
        features:
            fast: []
    ''')
    registry.package('''
        metadata:
            name: b
            version: 1.0.0
        dependencies:
            a:
                version: 2.0.0
                features: [fast]
    ''')
    registry.main()          # `python3 server.py` starts it, `... stop` stops it

A manifest is written like a `quackconfig.yaml` and translated into the JSON
the registry sends (`registry_manifest()`). A package is added by name and
version, or by a whole manifest whose `metadata` names it.

Starting the server needs `$DIT_TMP_DIR` (an exception is raised without
it). It listens on a free port of 127.0.0.1 and points
`network.default-registry-url` in `$DIT_TMP_DIR/.duck/config.yaml` at itself,
so every `duck` run inside the tmp dir uses it. The server runs in a detached
background process, so `PreCase` returns as soon as it listens. It stops:
  - when `@{cleanup_tmp_env}` removes `$DIT_TMP_DIR` (`tmp_env.py clean` stops
    it and waits until its port is free), so PostCase needs nothing extra,
  - on `python3 server.py stop` or `registry_server.py stop`,
  - by itself once `$DIT_TMP_DIR` is removed in any other way,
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
import select
import signal
import socketserver
import sys
import textwrap
import threading
import time
from abc import ABC, abstractmethod
from contextlib import AbstractContextManager
from dataclasses import dataclass, field
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path, PurePath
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

# In a manifest (`Package.manifest()`), this text is replaced by the URL of
# the running server, which is not known before the server starts.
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


def _wait_for_exit(pid: int, timeout: float | None) -> bool:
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
        # No pidfd (not Linux): poll instead.
        deadline = None if timeout is None else time.monotonic() + timeout
        while _is_alive(pid):
            if deadline is not None and time.monotonic() >= deadline:
                return False
            time.sleep(0.02)
        return True
    try:
        readable, _, _ = select.select([pidfd], [], [], timeout)
    finally:
        os.close(pidfd)
    if not readable:
        return False
    _is_alive(pid)  # reaps our own child
    return True


def _stop_pid(pid: int) -> None:
    try:
        os.kill(pid, signal.SIGTERM)
    except ProcessLookupError:
        return
    if _wait_for_exit(pid, STOP_TIMEOUT_SECONDS):
        return
    try:
        os.kill(pid, signal.SIGKILL)
    except ProcessLookupError:
        return
    _wait_for_exit(pid, None)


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


def _replace_placeholder(value: Any, url: str) -> Any:
    if isinstance(value, str):
        return value.replace(REGISTRY_URL_PLACEHOLDER, url)
    if isinstance(value, list):
        return [_replace_placeholder(item, url) for item in value]
    if isinstance(value, dict):
        return {key: _replace_placeholder(item, url) for key, item in value.items()}
    return value


# Every key a package manifest (`quackconfig.yaml`) may have, per section.
_MANIFEST_KEYS = ("metadata", "dependencies", "features", "profiles")
_METADATA_KEYS = ("name", "version", "authors", "license", "description", "external-libs",
                  "external-lib-paths")
_DEPENDENCY_KEYS = ("version", "source", "features", "pinned", "conditions")
_SOURCE_KEYS = ("registry-url", "name", "path", "git-url", "tag", "commit", "branch")
_CONDITION_KEYS = ("package-features",)
_PROFILE_KEYS = ("opt-level", "dvm-bytecode", "incremental", "c-std", "inherits")
# `opt-level` of a manifest -> the registry's name for it.
_OPT_LEVELS = {"0": "zero", "1": "one", "2": "two", "3": "three", "s": "s", "S": "s", "z": "z",
               "Z": "z"}


def _fail(where: str, message: str) -> None:
    raise RegistryServerError(f"`{where}` {message}")


def _mapping(value: Any, where: str) -> dict[str, Any]:
    """A YAML mapping; a key without a value (`None`) counts as an empty one."""
    if value is None:
        return {}
    if not isinstance(value, dict):
        _fail(where, f"must be a mapping, got {value!r}")
    return value


def _checked_keys(value: Any, allowed: Sequence[str], where: str) -> dict[str, Any]:
    mapping = _mapping(value, where)
    for key in mapping:
        if key not in allowed:
            _fail(where, f"has an unknown key `{key}` (known: {', '.join(allowed)})")
    return mapping


def _string(value: Any, where: str) -> str:
    if not isinstance(value, str):
        _fail(where, f"must be a string, got {value!r} (quote it in YAML)")
    return value


def _optional_string(value: Any, where: str) -> str | None:
    return None if value is None else _string(value, where)


def _boolean(value: Any, where: str) -> bool:
    if not isinstance(value, bool):
        _fail(where, f"must be true or false, got {value!r}")
    return value


def _strings(value: Any, where: str) -> list[str]:
    if value is None:
        return []
    if not isinstance(value, list):
        _fail(where, f"must be a list, got {value!r}")
    return [_string(item, f"{where}[{index}]") for index, item in enumerate(value)]


def _translate_versions(value: Any, where: str) -> list[str]:
    # Like duck: a list, or one string of versions separated by ` or `.
    if value is None:
        return []
    if isinstance(value, str):
        return [version.strip() for version in value.split(" or ")]
    return _strings(value, where)


def _translate_conditions(value: Any, where: str) -> dict[str, Any]:
    conditions = _checked_keys(value, _CONDITION_KEYS, where)
    features = conditions.get("package-features")
    return {"package-features": None if features is None
            else _strings(features, f"{where}.package-features")}


def _translate_source(value: Any, where: str) -> tuple[dict[str, Any], str | None]:
    """The registry source of a dependency, and the real package name if it is an alias."""
    if value is None:
        return {"type": "registry", "registry-url": REGISTRY_URL_PLACEHOLDER}, None
    if isinstance(value, str):
        return {"type": "registry", "registry-url": value}, None
    source = _checked_keys(value, _SOURCE_KEYS, where)
    name = _optional_string(source.get("name"), f"{where}.name")
    if "path" in source:
        _fail(f"{where}.path", "is a local dependency, which a registry cannot send")
    if "git-url" in source:
        if "registry-url" in source:
            _fail(where, "has both `registry-url` and `git-url`")
        return {
            "type": "git",
            "git-url": _string(source["git-url"], f"{where}.git-url"),
            "commit": _optional_string(source.get("commit"), f"{where}.commit"),
            "tag": _optional_string(source.get("tag"), f"{where}.tag"),
            "branch": _optional_string(source.get("branch"), f"{where}.branch"),
        }, name
    for key in ("commit", "tag", "branch"):
        if key in source:
            _fail(f"{where}.{key}", "needs a `git-url`")
    url = _string(source.get("registry-url", REGISTRY_URL_PLACEHOLDER), f"{where}.registry-url")
    return {"type": "registry", "registry-url": url}, name


def _translate_dependency_feature(value: Any, where: str) -> Any:
    if isinstance(value, str):
        return value
    feature = _mapping(value, where)
    if len(feature) != 1:
        _fail(where, f"must be a name or a one-key mapping `name: conditions`, got {value!r}")
    [(name, conditions)] = feature.items()
    return {_string(name, where): _translate_conditions(conditions, f"{where}.{name}")}


def _translate_dependency(key: str, value: Any, where: str) -> dict[str, Any]:
    dependency = _checked_keys(value, _DEPENDENCY_KEYS, where)
    source, name = _translate_source(dependency.get("source"), f"{where}.source")
    features = dependency.get("features")
    if features is not None and not isinstance(features, list):
        _fail(f"{where}.features", f"must be a list, got {features!r}")
    return {
        "name": name or key,
        "version": _translate_versions(dependency.get("version"), f"{where}.version"),
        "source": {"inner": source},
        "kind": "normal",
        "features": [_translate_dependency_feature(feature, f"{where}.features[{index}]")
                     for index, feature in enumerate(features or [])],
        "pinned": _boolean(dependency.get("pinned", False), f"{where}.pinned"),
        "conditions": _translate_conditions(dependency.get("conditions"), f"{where}.conditions"),
        # The key is the name the package is imported by; `source.name` the package fetched.
        "alias": key if name is not None and name != key else None,
    }


def _translate_profile(value: Any, where: str) -> dict[str, Any]:
    profile = dict(_checked_keys(value, _PROFILE_KEYS, where))
    if "opt-level" in profile:
        level = profile["opt-level"]
        # `bool` is an `int` in Python: `true` must not become level 1.
        translated = None if isinstance(level, bool) else _OPT_LEVELS.get(str(level))
        if translated is None:
            _fail(f"{where}.opt-level", f"must be 0, 1, 2, 3, s or z, got {level!r}")
        profile["opt-level"] = translated
    return profile


def _load_manifest(manifest: str | Mapping[str, Any]) -> dict[str, Any]:
    """A manifest as a mapping: YAML text (indentation is stripped) is loaded."""
    try:
        loaded = (yaml.safe_load(textwrap.dedent(manifest)) if isinstance(manifest, str)
                  else copy.deepcopy(dict(manifest)))
    except yaml.YAMLError as error:
        raise RegistryServerError(f"the manifest is not valid YAML: {error}") from error
    return _checked_keys(loaded, _MANIFEST_KEYS, "the manifest")


def manifest_name_and_version(manifest: str | Mapping[str, Any]) -> tuple[str, str]:
    """
    The `metadata.name` and `metadata.version` of a manifest written like a
    `quackconfig.yaml`. Raises `RegistryServerError` if one is missing.
    """
    metadata = _checked_keys(_load_manifest(manifest).get("metadata"), _METADATA_KEYS,
                             "metadata")
    for key in ("name", "version"):
        if key not in metadata:
            raise RegistryServerError(f"a manifest without `metadata.{key}` needs the package"
                                      f" added as `package(name, version)`")
    return (_string(metadata["name"], "metadata.name"),
            _string(metadata["version"], "metadata.version"))


def registry_manifest(manifest: str | Mapping[str, Any], name: str,
                      version: str) -> dict[str, Any]:
    """
    Translates a package manifest, written like a `quackconfig.yaml` (a YAML
    string, or the mapping it loads to), into the registry manifest (JSON
    object) of package `name` in `version`, the way duck publishes one.

    Every section is optional. `metadata.name`/`version` may be left out, and
    must match `name`/`version` when given. A dependency's `version` lists the
    exact versions it may resolve to. A dependency without a `registry-url` or
    `git-url` comes from this server; `REGISTRY_URL_PLACEHOLDER` in a string
    is replaced by the server's URL. Raises `RegistryServerError` for unknown
    keys and for values the registry format cannot hold (e.g. a local `path`).
    """
    try:
        sections = _load_manifest(manifest)
        metadata = _checked_keys(sections.get("metadata"), _METADATA_KEYS, "metadata")
        for key, expected in (("name", name), ("version", version)):
            if key in metadata and metadata[key] != expected:
                _fail(f"metadata.{key}", f"is `{metadata[key]}`, but the package was added as"
                      f" `{expected}`")
        dependencies = _mapping(sections.get("dependencies"), "dependencies")
        features = _mapping(sections.get("features"), "features")
        profiles = _mapping(sections.get("profiles"), "profiles")
        return {
            "metadata": {
                "version": version,
                "authors": _strings(metadata.get("authors"), "metadata.authors"),
                "license": _string(metadata.get("license", ""), "metadata.license"),
                "name": name,
                "description": _string(metadata.get("description", ""), "metadata.description"),
                "external-libs": _strings(metadata.get("external-libs"), "metadata.external-libs"),
                "external-lib-paths": _strings(metadata.get("external-lib-paths"),
                                               "metadata.external-lib-paths"),
            },
            "dependencies": [
                _translate_dependency(key, value, f"dependencies.{key}")
                for key, value in dependencies.items()
            ],
            "features": {
                _string(key, "features"): _strings(implied, f"features.{key}")
                for key, implied in features.items()
            },
            "profiles": {
                _string(key, "profiles"): _translate_profile(profile, f"profiles.{key}")
                for key, profile in profiles.items()
            },
        }
    except RegistryServerError as error:
        raise RegistryServerError(f"the manifest of {name} {version}: {error}") from error


@dataclass
class Package:
    """
    One version of a package: its registry manifest, set from a
    `quackconfig.yaml`-like manifest with `manifest()`, and its files. Every
    setter returns the package, so calls chain.
    """

    name: str
    version: str
    # The registry manifest; `REGISTRY_URL_PLACEHOLDER` is replaced per request.
    registry_manifest: dict[str, Any] = field(init=False)
    # Relative path -> content. Kept for serving package sources later.
    files: dict[PurePath, str] = field(default_factory=dict)

    def __post_init__(self) -> None:
        self.registry_manifest = registry_manifest({}, self.name, self.version)

    @classmethod
    def from_manifest(cls, manifest: str | Mapping[str, Any]) -> Package:
        """A package named by the `metadata.name`/`version` of its manifest."""
        return cls(*manifest_name_and_version(manifest)).manifest(manifest)

    def manifest(self, manifest: str | Mapping[str, Any]) -> Package:
        """
        Sets the manifest, written like a `quackconfig.yaml`: a YAML string
        (indentation is stripped) or the mapping it loads to. See
        `registry_manifest()` for how it is translated.
        """
        self.registry_manifest = registry_manifest(manifest, self.name, self.version)
        return self

    def file(self, path: str, content: str) -> Package:
        """Uploads a file at `path`, relative to the package root (not served yet)."""
        relative = PurePath(path)
        if relative.anchor or ".." in relative.parts or not relative.parts:
            raise RegistryServerError(f"package files need a relative path, got `{path}`")
        self.files[relative] = content
        return self

    def to_manifest(self, registry_url: str) -> dict[str, Any]:
        """The registry manifest (JSON object) of this package, served from `registry_url`."""
        return _replace_placeholder(self.registry_manifest, registry_url)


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
class RunningRegistry(AbstractContextManager["RunningRegistry"]):
    """A started server; `stop()` (or leaving the `with` block) stops it."""

    pid: int
    url: str
    tmp_dir: Path

    def stop(self) -> None:
        stop_server(self.tmp_dir)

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
