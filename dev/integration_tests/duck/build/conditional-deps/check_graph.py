# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
Checks the package graph `duck build` handed to duckc, as written in the `deps.json` of every
compilation unit.

Usage: check_graph.py <root-package> <expected-json>

`expected-json` maps the name of every package that must get its own compilation unit to:
* `features`: the features enabled for that package,
* `deps`: the names of its direct dependencies,
* `packages`: the names of all packages its unit passes to duckc.
Every list is compared regardless of order. A package that is missing from the map must not have
been compiled at all. The std unit (`std/`, no packages and no tasks) is checked to exist, but is
not part of the map.
"""

import json
import sys
from pathlib import Path

# Make ../../utilities.py import work
sys.path.append(str(Path(__file__).resolve().parents[2]))

from utilities import *

root_name, expected_text = sys.argv[1:]
expected = json.loads(expected_text)

layout = artifacts_for_profile(artifacts_dir_for_root(project_root(root_name)), "dev")

std_data = json.loads(deps_json_path_for_dep(layout / "std").read_text())
assert_eq(std_data, {"packages": [], "tasks": []})

actual: dict[str, dict[str, list[str]]] = {}
for unit_dir in sorted(layout.iterdir()):
    deps_json = deps_json_path_for_dep(unit_dir)
    if unit_dir.name == "std" or not deps_json.is_file():
        continue
    data = json.loads(deps_json.read_text())
    names = {package["id"]: package["name"] for package in data["packages"]}
    [task] = data["tasks"]
    [own] = [package for package in data["packages"] if package["id"] == task["package"]]
    actual[own["name"]] = {
        "features": sorted(own["features"]),
        "deps": sorted(names[dep["id"]] for dep in own["dependencies"]),
        "packages": sorted(names.values()),
    }

expected = {
    name: {key: sorted(value) for key, value in unit.items()} for name, unit in expected.items()
}

assert_eq(actual, expected)
