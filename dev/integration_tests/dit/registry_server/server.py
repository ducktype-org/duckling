# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""The mock registry the `registry_server` self-tests run against."""

import sys
from pathlib import Path

# Make `import registry_server` work.
sys.path.append(str(Path(__file__).resolve().parents[2] / "helpers"))

from registry_server import REGISTRY_URL_PLACEHOLDER, Registry

registry = Registry()
registry.package("a", "1.0.0")
registry.package("a", "2.0.0").feature("fast").feature("default", "fast")
registry.package("b", "1.0.0").metadata(authors=["Quack"]).dependency(
    "a", ["1.0.0", "2.0.0"], features=["fast", ("default", ["extra"])]
).dependency(
    "c", "0.1.0", git="https://example.com/c.git", tag="v0.1.0", alias="see"
).feature("extra").profile("dev", opt_level="zero").file("src/lib.dk", "fun f() = {}\n")
registry.package("raw", "1.0.0").manifest(
    {
        "metadata": {"name": "raw", "version": "1.0.0", "authors": [], "license": "MIT",
                     "description": "set by hand"},
        "dependencies": [{
            "name": "a",
            "version": ["1.0.0"],
            "source": {"inner": {"type": "registry", "registry-url": REGISTRY_URL_PLACEHOLDER}},
            "kind": "normal",
            "features": [],
            "pinned": True,
            "conditions": {"package-features": None},
        }],
        "features": {},
        "profiles": {},
    }
)

if __name__ == "__main__":
    registry.main()
