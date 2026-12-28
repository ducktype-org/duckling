# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""Checks of the mock registry helper; prints `ok` when everything holds."""

import json
import os
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

import yaml

sys.path.append(str(Path(__file__).resolve().parent))
sys.path.append(str(Path(__file__).resolve().parents[2] / "helpers"))

import registry_server as rs
import registry_server.builder.manifest as manifest_module
from server import registry


def fail(message: str) -> None:
    print(message)
    sys.exit(1)


def expect(condition: bool, message: str) -> None:
    if not condition:
        fail(message)


def get(url: str) -> tuple[int, Any]:
    try:
        with urllib.request.urlopen(url, timeout=5) as response:
            return response.status, json.loads(response.read())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())


def is_refused(url: str) -> bool:
    """
    Whether connecting to `url` is refused (ECONNREFUSED). On localhost that
    means no socket listens at its port. A reset connection does not count:
    the server still runs, it is only shutting down.
    """
    try:
        urllib.request.urlopen(url, timeout=5)
    except urllib.error.HTTPError:
        return False
    except urllib.error.URLError as error:
        return isinstance(error.reason, ConnectionRefusedError)
    except ConnectionError:
        return False
    return False


def wait_until_refused(url: str, timeout: float = rs.DEFAULT_STOP_TIMEOUT_SECONDS) -> None:
    """Waits at most `timeout` seconds until nothing listens at `url` anymore."""
    deadline = time.monotonic() + timeout
    while True:
        # Read the clock BEFORE the check: a slow last check must not fail a
        # server that stopped in time.
        now = time.monotonic()
        if is_refused(url):
            return
        expect(now < deadline, f"{url} still answers")
        time.sleep(0.05)


def tmp_dir() -> Path:
    return Path(os.environ["DIT_TMP_DIR"]).resolve()


def configured_url() -> str:
    return yaml.safe_load(rs.duck_config_path(tmp_dir()).read_text())["network"][
        "default-registry-url"]


# The checks: each `check_<name>` is one case of dit/testconfig.yaml, run as
# `check.py <name>` (see `CHECKS` at the bottom). Everything above is helpers.


def check_metadata() -> None:
    url = rs.server_url()
    expect(configured_url() == url, f"config.yaml points at {configured_url()}, not {url}")

    status, multi = get(f"{url}/packages/a")
    expect(status == 200, f"GET /packages/a: {status}")
    versions = [m["metadata"]["version"] for m in multi["packages_metadata"]]
    expect(versions == ["1.0.0", "2.0.0"], f"versions of a: {versions}")
    expect(multi["packages_metadata"][1]["features"] == {"fast": [], "default": ["fast"]},
           f"features of a 2.0.0: {multi['packages_metadata'][1]['features']}")

    status, b = get(f"{url}/packages/b/1.0.0")
    expect(status == 200, f"GET /packages/b/1.0.0: {status}")
    expect(b["metadata"] == {
        "version": "1.0.0", "authors": ["Duckling"], "license": "MIT", "name": "b",
        "description": "", "external-libs": [], "external-lib-paths": [],
    }, f"metadata of b: {b['metadata']}")
    expect(b["features"] == {"extra": []}, f"features of b: {b['features']}")
    expect(b["profiles"] == {"dev": {"opt-level": "zero"},
                             "small": {"opt-level": "s", "inherits": "dev"}},
           f"profiles of b: {b['profiles']}")
    a_dep, c_dep, d_dep = b["dependencies"]
    expect(a_dep == {
        "name": "a",
        "version": ["1.0.0", "2.0.0"],
        "source": {"inner": {"type": "registry", "registry-url": url}},
        "kind": "normal",
        "features": ["fast", {"default": {"package-features": ["extra"]}}],
        "pinned": False,
        "conditions": {"package-features": None},
        "alias": None,
    }, f"dependency a of b: {a_dep}")
    expect(c_dep == {
        "name": "c",
        "version": ["0.1.0"],
        "source": {"inner": {"type": "git", "git-url": "https://example.com/c.git",
                             "commit": None, "tag": "v0.1.0", "branch": None}},
        "kind": "normal",
        "features": [],
        "pinned": False,
        "conditions": {"package-features": None},
        "alias": "see",
    }, f"dependency see (c) of b: {c_dep}")
    expect(d_dep["source"]["inner"] == {"type": "registry", "registry-url": f"{url}/other"},
           f"placeholder not replaced: {d_dep}")
    expect(d_dep["pinned"] is True and d_dep["conditions"] == {"package-features": ["extra"]},
           f"dependency d of b: {d_dep}")

    status, a1 = get(f"{url}/packages/a/1.0.0")
    expect(status == 200, f"GET /packages/a/1.0.0: {status}")
    expect(a1 == {
        "metadata": {"version": "1.0.0", "authors": [], "license": "", "name": "a",
                     "description": "", "external-libs": [], "external-lib-paths": []},
        "dependencies": [], "features": {}, "profiles": {},
    }, f"a package without a manifest: {a1}")

    for path in ["/packages/missing", "/packages/a/9.9.9", "/packages/a/1.0.0/download", "/"]:
        status, _ = get(url + path)
        expect(status == 404, f"GET {path}: {status}, expected 404")


def manifest_error(manifest: str) -> str:
    try:
        rs.registry_manifest(manifest, "p", "1.0.0")
    except rs.RegistryServerError as error:
        return str(error)
    fail(f"no error for the manifest:\n{manifest}")
    return ""


def check_manifest_errors() -> None:
    cases = {
        "lints: {}": "the manifest of p 1.0.0: `the manifest` has an unknown key `lints`",
        "metadata: {name: q}":
            "the manifest of p 1.0.0: `metadata.name` is `q`, but the package was added as `p`",
        "dependencies: {a: {versions: 1.0.0}}":
            "the manifest of p 1.0.0: `dependencies.a` has an unknown key `versions`",
        "dependencies: {a: {source: {path: ../a}}}": "the manifest of p 1.0.0:"
            " `dependencies.a.source.path` is a local dependency, which a registry cannot send",
        "dependencies: {a: {version: 1.0.0, source: {tag: v1}}}":
            "the manifest of p 1.0.0: `dependencies.a.source.tag` needs a `git-url`",
        "profiles: {dev: {opt-level: 4}}":
            "the manifest of p 1.0.0: `profiles.dev.opt-level` must be 0, 1, 2, 3, s or z, got 4",
        "features: [a]": "the manifest of p 1.0.0: `features` must be a mapping, got ['a']",
    }
    # Without CHECK_INPUT, unknown keys are ignored and types are not checked.
    expect(not manifest_module.CHECK_INPUT, "CHECK_INPUT is on by default")
    unchecked = rs.registry_manifest("lints: {}\nmetadata: {license: MIT, extra: 1}", "p", "1.0.0")
    expect(unchecked["metadata"]["license"] == "MIT", f"unchecked manifest: {unchecked}")
    manifest_module.CHECK_INPUT = True
    for manifest, expected in cases.items():
        message = manifest_error(manifest)
        expect(message.startswith(expected), f"{manifest!r}: {message!r}\nexpected: {expected!r}")

    # A package added by its manifest alone takes its name and version from `metadata`.
    package = rs.Registry().package({"metadata": {"name": "p", "version": "1.0.0"}})
    expect((package.name, package.version) == ("p", "1.0.0"), f"package: {package}")
    named_cases = {
        "features: {fast: []}": "a manifest without `metadata.name` needs the package added as"
            " `package(name, version)`",
        "metadata: {name: p}": "a manifest without `metadata.version` needs the package added as"
            " `package(name, version)`",
        "metadata: {name: p, version: 1.0}": "`metadata.version` must be a string, got 1.0",
    }
    for manifest, expected in named_cases.items():
        try:
            rs.Registry().package(manifest)
            fail(f"no error for the package manifest:\n{manifest}")
        except rs.RegistryServerError as error:
            expect(str(error).startswith(expected),
                   f"{manifest!r}: {str(error)!r}\nexpected: {expected!r}")


def check_stop() -> None:
    url = rs.server_url()
    expect(rs.stop_server(), "stop_server() found no running server")
    expect(is_refused(url), f"{url} still answers after stop")
    expect(not (tmp_dir() / rs.STATE_DIR_NAME / "pid").exists(), "pid file left behind")
    expect(not rs.stop_server(), "a second stop_server() found a server")


def check_config_kept() -> None:
    config = yaml.safe_load(rs.duck_config_path(tmp_dir()).read_text())
    expect(config["security"] == {"typos": {"enabled": True}}, f"config lost a key: {config}")
    expect(config["network"]["use-git-cli"] is True, f"config lost a key: {config}")
    expect(config["network"]["default-registry-url"] == rs.server_url(), f"config: {config}")


def check_cleanup_tmp_env() -> None:
    url = rs.server_url()
    tmp_env = Path(__file__).resolve().parents[2] / "helpers" / "tmp_env.py"
    subprocess.run([sys.executable, str(tmp_env), "clean"], check=True)
    expect(not tmp_dir().exists(), "tmp_env.py clean left the tmp dir behind")
    # No waiting: `clean` returns only once the server is gone.
    expect(is_refused(url), f"{url} still answers after tmp_env.py clean")


def check_stopped() -> None:
    expect(is_refused(rs.server_url()), f"{rs.server_url()} still answers after stop")
    expect(not (tmp_dir() / rs.STATE_DIR_NAME / "pid").exists(), "pid file left behind")


def check_stop_timeout() -> None:
    expected = float(sys.argv[2])
    stored = float((tmp_dir() / rs.STATE_DIR_NAME / "stop_timeout").read_text())
    expect(stored == expected, f"stop timeout {stored}, expected {expected}")


def check_lifetime_from_args() -> None:
    # Started with `--lifetime` shorter than this wait.
    wait_until_refused(rs.server_url(), timeout=float(sys.argv[2]))


def check_tmp_dir_removed() -> None:
    url = rs.server_url()
    shutil.rmtree(tmp_dir())
    wait_until_refused(url)


def check_context_manager() -> None:
    with registry.start() as running:
        status, _ = get(f"{running.url}/packages/a/1.0.0")
        expect(status == 200, f"GET /packages/a/1.0.0: {status}")
        try:
            registry.start()
            fail("a second start() for the same tmp dir did not raise")
        except rs.RegistryServerError:
            pass
    expect(is_refused(running.url), f"{running.url} still answers after the `with` block")


def check_lifetime() -> None:
    short_lived = rs.Registry(lifetime=0.5)
    short_lived.package("a", "1.0.0")
    running = short_lived.start()
    status, _ = get(f"{running.url}/packages/a/1.0.0")
    expect(status == 200, f"GET /packages/a/1.0.0: {status}")
    wait_until_refused(running.url)


CHECKS = {
    "metadata": check_metadata,
    "manifest_errors": check_manifest_errors,
    "stop": check_stop,
    "config_kept": check_config_kept,
    "cleanup_tmp_env": check_cleanup_tmp_env,
    "stopped": check_stopped,
    "stop_timeout": check_stop_timeout,
    "lifetime_from_args": check_lifetime_from_args,
    "tmp_dir_removed": check_tmp_dir_removed,
    "context_manager": check_context_manager,
    "lifetime": check_lifetime,
}

if __name__ == "__main__":
    CHECKS[sys.argv[1]]()
    print("ok")
