# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

import json
import os
from pathlib import Path
from shutil import rmtree

from .helpers import (
    bash_command,
    log_info,
    with_venv,
    check_if_compilers_are_compatible,
    supports_cmake_linker_type,
    should_add_linker_flags,
    exit_with_error,
)

from ...jit.llvm_tools import LLVM_TOOLS

def setup_build_impl(
    build_dir,
    build_system,
    type,
    docs,
    cxx_compiler,
    cc_compiler,
    ccache,
    coverage,
    coverage_opt_level,
    linker,
    allocator,
    shared_libs,
    strip_symbol_information,
    disable_unity_compilation,
    enable_link_time_optimization,
    clang_for_builtins,
    sanitizer,
    use_replxx,
    jit,
    llvm_tools_list,
    embed_assets,
    build_static_icu,
    fixed_std_path,
    link_static_zstd,
):

    check_if_compilers_are_compatible(cxx_compiler, cc_compiler)

    # If LTO is enabled, ensure we're using Clang and LLD
    if enable_link_time_optimization:
        if "clang++" not in cxx_compiler:
            exit_with_error(
                f"Link-time optimization (LTO) requires Clang compiler. "
                f"Current compiler: {cxx_compiler}. "
                f"Please use --cxx-compiler to specify a Clang compiler (e.g., clang++-23)."
            )
        if linker != "lld":
            log_info("LTO enabled: Setting linker to lld")
            linker = "lld"

    bld = Path(build_dir)
    if bld.exists():
        # Delete old cache
        try:
            (bld / Path("CMakeCache.txt")).unlink()
            rmtree(bld / Path("CMakeFiles"))
        except FileNotFoundError:
            pass

    # Shared CMake File API queries, answered on every configure of this build dir.
    # codemodel: `./toolbox.py test` lists the build_*_tests targets from it.
    # cache, toolchains, cmakeFiles: what VS Code CMake Tools reads besides the code model. The
    # devcontainers set `cmake.skipConfigureIfCachePresent`, so CMake Tools never configures (and
    # never adds its own query) here; without these it fails with "No cache object found" and shows
    # no build/launch targets and no tests.
    bash_command(f"mkdir -p {build_dir}/.cmake/api/v1/query/")
    for query in ("codemodel-v2", "cache-v2", "toolchains-v1", "cmakeFiles-v1"):
        bash_command(f"touch {build_dir}/.cmake/api/v1/query/{query}")

    cmd_parts = [
        f"cmake",
        f"-B {build_dir}",
        f'-G "{build_system}"',
        f"-D CMAKE_BUILD_TYPE={type}",
        f"-D BUILD_DOCS={'ON' if docs else 'OFF'}",
        f"-D CMAKE_CXX_COMPILER={cxx_compiler}",
        f"-D CMAKE_C_COMPILER={cc_compiler}",
        f"-D USE_CCACHE={'ON' if ccache else 'OFF'}",
        f"-D ENABLE_COVERAGE={'true' if coverage else 'false'}",
        f"-D ALLOCATOR={allocator.upper()}",
        f"-D BUILD_SHARED_LIBS={'ON' if shared_libs else 'OFF'}",
        f"-D STRIP_SYMBOL_INFORMATION={'ON' if strip_symbol_information else 'OFF'}",
        f"-D DISABLE_UNITY_COMPILATION={'ON' if disable_unity_compilation else 'OFF'}",
        f"-D ENABLE_LINK_TIME_OPTIMIZATION={'ON' if enable_link_time_optimization else 'OFF'}",
        f"-D JIT_ENABLED={'ON' if jit.is_jit_enabled() else 'OFF'}",
        f"-D USE_REPLXX={'ON' if use_replxx else 'OFF'}",
        f"-D EMBED_ASSETS={'ON' if embed_assets else 'OFF'}",
        f"-D BUILD_STATIC_ICU={'ON' if build_static_icu else 'OFF'}",
        f"-D USE_FIXED_STD_PATH={'ON' if fixed_std_path else 'OFF'}",
        f"-D LINK_STATIC_ZSTD={'ON' if link_static_zstd else 'OFF'}",
    ]
    if sanitizer:
        cmd_parts.append(f"-D SANITIZER={sanitizer.upper()}")
    if coverage:
        cmd_parts.append(f"-D COVERAGE_OPT_LEVEL={coverage_opt_level or ''}")
    if clang_for_builtins:
        cmd_parts.append(f"-D CLANG_BIN={clang_for_builtins}")

    if should_add_linker_flags(linker):
        if supports_cmake_linker_type():
            cmd_parts.append(f"-D CMAKE_LINKER_TYPE={linker.upper()}")
        else:
            cmd_parts.append(f'-D CMAKE_EXE_LINKER_FLAGS="-fuse-ld={linker.lower()}"')

    if jit.is_jit_enabled():
        cmd_parts.append(f"-D CNP_ENABLED={'ON' if jit.is_cnp_enabled() else 'OFF'}")
        cmd_parts.extend([
            f"-D {tool.macro()}={llvm_tools_list[tool.param()]}"
            for tool in LLVM_TOOLS
        ])


    cmd = " ".join(cmd_parts)

    log_info("Setting up a build folder...")
    uses_venv = bool(docs or coverage or jit.is_jit_enabled())
    if uses_venv:
        with_venv(cmd)
    else:
        bash_command(cmd)

    write_cmake_user_preset(build_dir, build_system, cmd_parts, uses_venv)


USER_PRESETS_FILE = "CMakeUserPresets.json"
TOOLBOX_VENDOR = "ducktype.org/toolbox"


def write_cmake_user_preset(
    build_dir: str, generator: str, cmd_parts: list[str], uses_venv: bool
) -> None:
    """
    Record how this build dir was configured as a configure preset in dev/CMakeUserPresets.json
    (gitignored, per developer). IDEs that read presets (VS Code CMake Tools, CLion) then configure
    it exactly like setup-build did, instead of with a compiler and build type of their own, and
    picking a preset there picks the build dir. Presets this function did not write are left alone.
    """
    cache = {}
    for part in cmd_parts:
        if part.startswith("-D "):
            name, _, value = part[len("-D "):].partition("=")
            cache[name] = value.strip('"')

    rel_dir = os.path.normpath(build_dir)
    name = Path(rel_dir).name
    binary_dir = rel_dir if os.path.isabs(rel_dir) else "${sourceDir}/" + rel_dir
    preset = {
        "name": name,
        "displayName": (
            f"{name} ({cache.get('CMAKE_BUILD_TYPE', '?')}, "
            f"{Path(cache.get('CMAKE_CXX_COMPILER', '?')).name})"
        ),
        "description": "Written by ./toolbox.py setup-build, which overwrites it when run again.",
        "generator": generator,
        "binaryDir": binary_dir,
        "cacheVariables": cache,
        "vendor": {TOOLBOX_VENDOR: {}},
    }
    if uses_venv:
        # setup-build ran CMake with the venv activated (docs, coverage and JIT need its Python).
        preset["environment"] = {
            "VIRTUAL_ENV": "${sourceDir}/.venv",
            "PATH": "${sourceDir}/.venv/bin:$penv{PATH}",
        }

    path = Path(USER_PRESETS_FILE)
    data = {"version": 3, "configurePresets": []}
    if path.exists():
        try:
            data = json.loads(path.read_text())
        except ValueError:
            log_info(f"{USER_PRESETS_FILE} is not valid JSON, so no CMake preset was written for {name}.")
            return

    presets = data.setdefault("configurePresets", [])
    for index, existing in enumerate(presets):
        if existing.get("name") == name:
            if TOOLBOX_VENDOR not in existing.get("vendor", {}):
                log_info(f'{USER_PRESETS_FILE} already has a preset "{name}" of your own; left it as it is.')
                return
            presets[index] = preset
            break
    else:
        presets.append(preset)
    data["version"] = max(int(data.get("version", 3)), 3)

    path.write_text(json.dumps(data, indent=4) + "\n")
    log_info(f'CMake preset "{name}" written to {USER_PRESETS_FILE} (for IDEs).')
