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
registry.package("a", "2.0.0").manifest("""
    features:
        fast: []
        default: [fast]
""")
registry.package(f"""
    metadata:
        name: b
        version: 1.0.0
        authors: [Duckling]
        license: MIT
    dependencies:
        a:
            version: 1.0.0 or 2.0.0
            features: [fast, default: {{package-features: [extra]}}]
        see:
            version: 0.1.0
            source:
                name: c
                git-url: https://example.com/c.git
                tag: v0.1.0
        d:
            version: [1.0.0]
            source: "{REGISTRY_URL_PLACEHOLDER}/other"
            pinned: true
            conditions:
                package-features: [extra]
    features:
        extra:
    profiles:
        dev:
            opt-level: 0
        small:
            opt-level: s
            inherits: dev
""").file("src/lib.dk", "fun f() = {}\n")

if __name__ == "__main__":
    registry.main()
