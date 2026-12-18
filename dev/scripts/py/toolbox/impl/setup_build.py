# Copyright 2026 DuckType LLC
#
# This file is part of the Duckling project, licensed under the DuckType
# Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
# of this repository or https://ducktype.org/licenses/DTCL-1.0

from pathlib import Path
from shlex import quote
from shutil import rmtree

from .cmake_user_presets import write_cmake_user_preset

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

    cache_variables = {
        "CMAKE_BUILD_TYPE": type,
        "BUILD_DOCS": "ON" if docs else "OFF",
        "CMAKE_CXX_COMPILER": cxx_compiler,
        "CMAKE_C_COMPILER": cc_compiler,
        "USE_CCACHE": "ON" if ccache else "OFF",
        "ENABLE_COVERAGE": "true" if coverage else "false",
        "ALLOCATOR": allocator.upper(),
        "BUILD_SHARED_LIBS": "ON" if shared_libs else "OFF",
        "STRIP_SYMBOL_INFORMATION": "ON" if strip_symbol_information else "OFF",
        "DISABLE_UNITY_COMPILATION": "ON" if disable_unity_compilation else "OFF",
        "ENABLE_LINK_TIME_OPTIMIZATION": "ON" if enable_link_time_optimization else "OFF",
        "JIT_ENABLED": "ON" if jit.is_jit_enabled() else "OFF",
        "USE_REPLXX": "ON" if use_replxx else "OFF",
        "EMBED_ASSETS": "ON" if embed_assets else "OFF",
        "BUILD_STATIC_ICU": "ON" if build_static_icu else "OFF",
        "USE_FIXED_STD_PATH": "ON" if fixed_std_path else "OFF",
        "LINK_STATIC_ZSTD": "ON" if link_static_zstd else "OFF",
    }
    if sanitizer:
        cache_variables["SANITIZER"] = sanitizer.upper()
    if coverage:
        cache_variables["COVERAGE_OPT_LEVEL"] = coverage_opt_level or ""
    if clang_for_builtins:
        cache_variables["CLANG_BIN"] = clang_for_builtins

    if should_add_linker_flags(linker):
        if supports_cmake_linker_type():
            cache_variables["CMAKE_LINKER_TYPE"] = linker.upper()
        else:
            cache_variables["CMAKE_EXE_LINKER_FLAGS"] = f"-fuse-ld={linker.lower()}"

    if jit.is_jit_enabled():
        cache_variables["CNP_ENABLED"] = "ON" if jit.is_cnp_enabled() else "OFF"
        for tool in LLVM_TOOLS:
            cache_variables[tool.macro()] = llvm_tools_list[tool.param()]

    cmd = " ".join(
        ["cmake", f"-B {quote(build_dir)}", f"-G {quote(build_system)}"]
        + [f"-D {name}={quote(value)}" for name, value in cache_variables.items()]
    )

    log_info("Setting up a build folder...")
    uses_venv = bool(docs or coverage or jit.is_jit_enabled())
    if uses_venv:
        with_venv(cmd)
    else:
        bash_command(cmd)

    write_cmake_user_preset(build_dir, build_system, cache_variables, uses_venv)
