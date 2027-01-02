# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""The duck config (`$DIT_TMP_DIR/.duck/config.yaml`) that points duck at the server."""

from __future__ import annotations

from pathlib import Path
from typing import Any

import yaml

from .errors import RegistryServerError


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
