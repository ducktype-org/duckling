#!/usr/bin/env python3
# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""
Command line without package definitions, run as `python3 helpers/registry_server`
(or `python3 -m registry_server`):
    stop [--stop-timeout S]  -- stop the server of $DIT_TMP_DIR, if any
    url                      -- print the URL of the server of $DIT_TMP_DIR
"""

import argparse
import sys
from pathlib import Path

if not __package__:
    # Run as a directory: Python put this directory itself on sys.path, which
    # would make `server`, `registry`, ... importable as top-level modules.
    # Import the package by its name instead.
    _PACKAGE_DIR = Path(__file__).resolve().parent
    sys.path[:] = [entry for entry in sys.path if Path(entry or ".").resolve() != _PACKAGE_DIR]
    sys.path.insert(0, str(_PACKAGE_DIR.parent))

from registry_server.registry import positive_seconds  # noqa: E402
from registry_server.registry.state import server_url, stop_server  # noqa: E402


def main() -> None:
    parser = argparse.ArgumentParser(prog="registry_server",
                                     description="Controls the mock registry of $DIT_TMP_DIR.")
    commands = parser.add_subparsers(dest="command", required=True)
    stop = commands.add_parser("stop", help="stop the server, if one runs")
    stop.add_argument("--stop-timeout", type=positive_seconds,
                      help="seconds to wait before killing it (default: the one it was"
                           " started with)")
    commands.add_parser("url", help="print the server's URL")
    args = parser.parse_args()
    if args.command == "stop":
        stop_server(timeout=args.stop_timeout)
    else:
        print(server_url())


if __name__ == "__main__":
    main()
