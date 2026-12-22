# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""Checks of the mock registry helper; prints `ok` when everything holds."""

import json
import os
import shutil
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

sys.path.append(str(Path(__file__).resolve().parent))
sys.path.append(str(Path(__file__).resolve().parents[2] / "helpers"))

import registry_server as rs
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
    """Whether nothing listens at `url`. A reset connection means it is still shutting down."""
    try:
        urllib.request.urlopen(url, timeout=5)
    except urllib.error.HTTPError:
        return False
    except urllib.error.URLError as error:
        return isinstance(error.reason, ConnectionRefusedError)
    except ConnectionError:
        return False
    return False


def wait_until_refused(url: str) -> None:
    deadline = time.monotonic() + 5
    while not is_refused(url):
        expect(time.monotonic() < deadline, f"{url} still answers")
        time.sleep(0.05)


def tmp_dir() -> Path:
    return Path(os.environ["DIT_TMP_DIR"]).resolve()


def configured_url() -> str:
    return rs.yaml.safe_load(rs.duck_config_path(tmp_dir()).read_text())["network"][
        "default-registry-url"]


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
    expect(b["metadata"]["authors"] == ["Quack"], f"authors of b: {b['metadata']['authors']}")
    expect(b["profiles"] == {"dev": {"opt-level": "zero"}}, f"profiles of b: {b['profiles']}")
    a_dep, c_dep = b["dependencies"]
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
    expect(c_dep["source"]["inner"] == {"type": "git", "git-url": "https://example.com/c.git",
                                        "commit": None, "tag": "v0.1.0", "branch": None},
           f"dependency c of b: {c_dep}")
    expect(c_dep["alias"] == "see", f"alias of c: {c_dep['alias']}")

    status, raw = get(f"{url}/packages/raw/1.0.0")
    expect(status == 200, f"GET /packages/raw/1.0.0: {status}")
    expect(raw["metadata"]["description"] == "set by hand", f"raw manifest: {raw}")
    expect(raw["dependencies"][0]["source"]["inner"]["registry-url"] == url,
           f"placeholder not replaced: {raw['dependencies'][0]}")

    for path in ["/packages/missing", "/packages/a/9.9.9", "/packages/a/1.0.0/download", "/"]:
        status, _ = get(url + path)
        expect(status == 404, f"GET {path}: {status}, expected 404")


def check_stop() -> None:
    url = rs.server_url()
    expect(rs.stop_server(), "stop_server() found no running server")
    expect(is_refused(url), f"{url} still answers after stop")
    expect(not (tmp_dir() / rs.STATE_DIR_NAME / "pid").exists(), "pid file left behind")
    expect(not rs.stop_server(), "a second stop_server() found a server")


def check_config_kept() -> None:
    config = rs.yaml.safe_load(rs.duck_config_path(tmp_dir()).read_text())
    expect(config["security"] == {"typos": {"enabled": True}}, f"config lost a key: {config}")
    expect(config["network"]["use-git-cli"] is True, f"config lost a key: {config}")
    expect(config["network"]["default-registry-url"] == rs.server_url(), f"config: {config}")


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
    "stop": check_stop,
    "config_kept": check_config_kept,
    "tmp_dir_removed": check_tmp_dir_removed,
    "context_manager": check_context_manager,
    "lifetime": check_lifetime,
}

if __name__ == "__main__":
    CHECKS[sys.argv[1]]()
    print("ok")
