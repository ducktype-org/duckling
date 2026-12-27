# Duck linter

Duck linter is a simple python program, analyzing source code in order to check for some of the code conventions.

It currently performs checks listed below.


## Checks

### Relative import check

This check ensures that imports of the form `#include "..."` actually point to the file that is
located in `source-file-directory / include-string`.

The compilers usually silently fallback to `#include <...>` on failed relative import.

### Raw platform macro check

This check rejects `#ifdef`, `#ifndef` and `defined(...)` tests of compiler-predefined OS,
architecture and compiler macros (`__APPLE__`, `__linux__`, `_WIN32`, `__aarch64__`,
`__x86_64__`, `__clang__`, `__GNUC__`, `_MSC_VER`, ...). Use the `BASE_TARGET_*` names from
`<base/config/target_info.hpp>` instead: they are always defined to `0` or `1`, so write
`#if BASE_TARGET_OS_MACOS`, never `#ifdef`. Platform-specific code itself belongs in the
`os_utils` module.

`target_info.hpp` is the only file allowed to read the raw macros. A version comparison such as
`__GNUG__ >= 15` has no `BASE_TARGET_*` equivalent and is not flagged.

This check has no automatic fix.
