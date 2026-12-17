#!/usr/bin/env python3
# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

"""Checks that a Linux package runs on the oldest supported Ubuntu.

1. Every ELF binary in `<package>/bin` must not need a glibc newer than `--max-glibc`, nor a
   libstdc++ newer than `--max-glibcxx` (the C++ products link it statically, see
   LINK_STATIC_LIBSTDCXX; duck links it dynamically).
2. In a `ubuntu:<--ubuntu>` container, every binary must load, and duckc must compile a
   sample package that VM then runs.
"""

import argparse
import pathlib
import re
import subprocess
import sys

SAMPLE_PACKAGE = "dev/integration_tests/compiler/features/version_0_1/float_literals/duck_modules/float_literals_test"

SMOKE_SCRIPT = """
set -e
apt-get update -qq > /dev/null
# duckc archives the compiled packages with `ar`
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends binutils > /dev/null
for bin in {binaries}; do
    if ldd "/package/bin/$bin" | grep "not found"; then
        echo "$bin does not load"
        exit 1
    fi
done
/package/bin/duckc compile_package /sample/{sample_name} -a /tmp/build -n package --dvm-backend
/package/bin/VM run /tmp/build/package_dvm.dbc
"""


def version_key(version: str):
    return tuple(int(part) for part in version.split("."))


def is_elf(path: pathlib.Path) -> bool:
    with path.open("rb") as file:
        return file.read(4) == b"\x7fELF"


def required_versions(binary: pathlib.Path, prefix: str):
    symbols = subprocess.run(["objdump", "-T", str(binary)], check=True, capture_output=True, text=True).stdout
    return sorted(set(re.findall(rf"\b{prefix}_([0-9.]+)\b", symbols)), key=version_key)


def check_symbols(binaries, limits) -> bool:
    ok = True
    for binary in binaries:
        newest = []
        for prefix, max_version in limits:
            versions = required_versions(binary, prefix)
            if not versions:
                newest.append(f"no {prefix}")
                continue
            newest.append(f"{prefix}_{versions[-1]}")
            if version_key(versions[-1]) > version_key(max_version):
                print(f"::error::{binary.name} needs {prefix}_{versions[-1]}, newer than {prefix}_{max_version}")
                ok = False
        print(f"{binary.name}: needs at most {', '.join(newest)}")
    return ok


def run_smoke_test(package: pathlib.Path, repo: pathlib.Path, binaries, ubuntu: str) -> bool:
    sample = (repo / SAMPLE_PACKAGE).resolve()
    script = SMOKE_SCRIPT.format(binaries=" ".join(binary.name for binary in binaries), sample_name=sample.name)
    command = [
        "docker", "run", "--rm",
        "-v", f"{package.resolve()}:/package:ro",
        # duckc needs the package directory to be named after its main source file
        "-v", f"{sample}:/sample/{sample.name}:ro",
        f"ubuntu:{ubuntu}", "bash", "-c", script,
    ]
    print(f"Running the package on ubuntu:{ubuntu}", flush=True)
    if subprocess.run(command).returncode != 0:
        print(f"::error::The package does not run on ubuntu:{ubuntu}")
        return False
    return True


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("package", type=pathlib.Path, help="Package directory (with bin/ inside)")
    parser.add_argument("--repo", type=pathlib.Path, required=True, help="Duckling checkout (for the sample package)")
    parser.add_argument("--max-glibc", required=True, help="Newest glibc the binaries may need, e.g. 2.39")
    parser.add_argument("--max-glibcxx", required=True, help="Newest libstdc++ the binaries may need, e.g. 3.4.33")
    parser.add_argument("--ubuntu", required=True, help="Ubuntu release to run the package on, e.g. 24.04")
    args = parser.parse_args()

    binaries = sorted(path for path in (args.package / "bin").iterdir() if path.is_file() and is_elf(path))
    if not binaries:
        print(f"::error::No binaries in {args.package / 'bin'}")
        return 1

    ok = check_symbols(binaries, [("GLIBC", args.max_glibc), ("GLIBCXX", args.max_glibcxx)])
    ok = run_smoke_test(args.package, args.repo, binaries, args.ubuntu) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
