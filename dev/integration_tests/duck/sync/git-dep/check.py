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

expected_version = sys.argv[1]

metadata = default_duck_home() / "storage" / "venv" / "foo" / "metadata"
check_venv_metadata(metadata)
freeze = get_venv_freeze(metadata)

[gitdep] = freeze["dependencies"]
assert_eq(gitdep["name"], "gitdep")
assert_eq(gitdep["version"], expected_version)
assert gitdep["source"].startswith("git+"), gitdep["source"]
