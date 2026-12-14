# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

import sys
from pathlib import Path

# Make ../../utilities.py import work
sys.path.append(str(Path(__file__).resolve().parents[2]))

from utilities import *


def pkg(name: str, *, version: str = "1.0.0", features: tuple[str, ...] = (),
        deps: tuple[str, ...] = ()) -> dict:
    return {"name": name, "version": version, "features": list(features),
            "dependencies": list(deps)}


scenario = sys.argv[1]
if scenario == "unchanged":
    expected = [pkg("bar", features=("x", "y"))]
elif scenario == "removed-feature":
    expected = [pkg("bar", features=("x",))]
elif scenario == "not-expansion-closed":
    expected = [pkg("bar", features=("x", "y", "z"))]
elif scenario == "disabled-dep":
    # `baz` is gone, and `bar` keeps its frozen features.
    expected = [pkg("bar", features=("x",))]
elif scenario == "version-changed":
    bumped = sys.argv[2]
    expected = [
        pkg("bar", deps=("baz",)),
        pkg("baz", deps=("qux",)),
        pkg("qux"),
    ]
    for p in expected:
        if p["name"] == bumped:
            p["version"] = "2.0.0"
else:
    raise ValueError(f"unknown scenario {scenario}")

metadata = default_duck_home() / "storage" / "venv" / "foo" / "metadata"
check_venv_metadata(metadata)
freeze = get_venv_freeze(metadata)

assert_eq(freeze["root"]["dependencies"], [f"bar local+file://{project_root('bar')}"])
actual = sorted(
    (
        {
            "name": p["name"],
            "version": p["version"],
            "features": sorted(p["features"]),
            # Each entry is "<name> <source>".
            "dependencies": sorted(dep.split(" ")[0] for dep in p["dependencies"]),
        }
        for p in freeze["dependencies"]
    ),
    key=lambda p: p["name"],
)
assert_eq(actual, expected)
