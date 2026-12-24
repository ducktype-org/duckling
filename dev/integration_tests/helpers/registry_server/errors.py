# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""The one exception type of the mock registry."""


class RegistryServerError(Exception):
    """A mock registry could not be set up, started or stopped."""
