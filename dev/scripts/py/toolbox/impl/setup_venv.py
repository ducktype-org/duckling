# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

from pathlib import Path
from os import path as os_path
from shutil import rmtree
from sys import executable, version_info

from .helpers import (
    bash_command,
    log_info,
    with_venv,
)

"""
Path to requirements.txt file relative to "dev/" directory 
(where toolbox.py is).
"""
requirements_path = "requirements.txt"


def venv_python_version() -> str | None:
    """The "major.minor" Python version .venv was created with, from its pyvenv.cfg."""
    try:
        for line in Path(".venv", "pyvenv.cfg").read_text().splitlines():
            key, _, value = line.partition("=")
            if key.strip() in ("version", "version_info"):
                return ".".join(value.strip().split(".")[:2])
    except OSError:
        pass
    return None


def setup_venv_impl():
    # A venv only works with the Python it was created with: its packages live in
    # lib/python<major.minor>/. After the Python changes (e.g. the dockling-dev image moving to a
    # new Ubuntu release) the old one imports nothing, so make a new one.
    current = f"{version_info.major}.{version_info.minor}"
    created_with = venv_python_version()
    if Path(".venv").exists() and created_with != current:
        log_info(f"Venv was created with Python {created_with}, this is {current}: recreating it.")
        rmtree(".venv")

    if not Path(".venv").exists():
        log_info("Creating venv...")
        bash_command(executable + " -m venv .venv")
        log_info("Downloading venv dependencies...")
        venv_python = os_path.join(".venv", "bin", "python")
        with_venv(venv_python + " -m pip install -r " + requirements_path)
        log_info("Done creating venv.")
    else:
        log_info("Venv already exits. Skip.")
