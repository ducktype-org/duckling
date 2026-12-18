# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
Records how `setup-build` configured a build dir as a configure preset in
`dev/CMakeUserPresets.json` (gitignored, per developer). IDEs that read presets
(VS Code CMake Tools, CLion) then configure the build dir exactly like
`setup-build` did, and picking a preset there picks the build dir.
"""

import json
from pathlib import Path

from .helpers import log_info

USER_PRESETS_FILE = Path("CMakeUserPresets.json")

"""Marks the presets this module writes; it never touches any other preset."""
TOOLBOX_VENDOR = "ducktype.org/toolbox"


def write_cmake_user_preset(
    build_dir: str, generator: str, cache_variables: dict[str, str], uses_venv: bool
) -> None:
    preset = _make_preset(build_dir, generator, cache_variables, uses_venv)

    try:
        data = json.loads(USER_PRESETS_FILE.read_text())
    except FileNotFoundError:
        data = {"version": 3}
    except ValueError:
        log_info(f"{USER_PRESETS_FILE} is not valid JSON, so no CMake preset was written.")
        return

    presets = data.setdefault("configurePresets", [])
    existing = next((p for p in presets if p.get("name") == preset["name"]), None)
    if existing is None:
        presets.append(preset)
    elif TOOLBOX_VENDOR in existing.get("vendor", {}):
        # The name is the build dir's last path component, so two build dirs can share it.
        if existing.get("binaryDir") != preset["binaryDir"]:
            log_info(
                f'CMake preset "{preset["name"]}" was for {existing.get("binaryDir")}; '
                f'it is now for {preset["binaryDir"]}.'
            )
        presets[presets.index(existing)] = preset
    else:
        log_info(f'{USER_PRESETS_FILE} already has a preset "{preset["name"]}" of your own; left it as it is.')
        return
    # `$penv{}` needs version 3.
    data["version"] = max(int(data.get("version", 3)), 3)

    USER_PRESETS_FILE.write_text(json.dumps(data, indent=4) + "\n")
    log_info(f'CMake preset "{preset["name"]}" written to {USER_PRESETS_FILE} (for IDEs).')


def _make_preset(
    build_dir: str, generator: str, cache_variables: dict[str, str], uses_venv: bool
) -> dict:
    build_path = Path(build_dir)
    name = build_path.name
    build_type = cache_variables.get("CMAKE_BUILD_TYPE", "?")
    compiler = Path(cache_variables.get("CMAKE_CXX_COMPILER", "?")).name

    preset = {
        "name": name,
        "displayName": f"{name} ({build_type}, {compiler})",
        "description": "Written by ./toolbox.py setup-build, which overwrites it when run again.",
        "generator": generator,
        "binaryDir": str(build_path) if build_path.is_absolute() else f"${{sourceDir}}/{build_path}",
        "cacheVariables": dict(cache_variables),
        "vendor": {TOOLBOX_VENDOR: {}},
    }
    if uses_venv:
        # setup-build ran CMake with the venv activated.
        preset["environment"] = {
            "VIRTUAL_ENV": "${sourceDir}/.venv",
            "PATH": "${sourceDir}/.venv/bin:$penv{PATH}",
        }
    return preset
