# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

import sys
from pathlib import Path

# Make ../../../utilities.py import work
sys.path.append(str(Path(__file__).resolve().parents[3]))

from utilities import *

venv = default_duck_home() / "storage" / "venv" / "foo"
metadata = venv / "metadata"

check_files_equal(metadata, venv / "metadata.old")
# The hash covers the whole file, so leftover bytes from the longer metadata would break it.
check_venv_metadata(metadata)

freeze = get_venv_freeze(metadata)
assert_eq(freeze["root"]["dependencies"], [])
assert_eq(freeze["dependencies"], [])
