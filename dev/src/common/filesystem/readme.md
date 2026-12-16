# Filesystem Module

The **Filesystem Module** represents the final abstraction layer in Duckling between the real filesystem and the internal compiler operations. It provides a unified interface for handling different types of files and directories through the `File` class and `FileManager` utilities.

## Overview

The `File` class abstracts and unifies operations across two different file types:
- **Physical files**: Files that exist on the actual filesystem
- **Virtual files**: Files managed by the internal Virtual Filesystem (VFS)

A file in the system's temporary directory is a physical file - the temp directory is an
ordinary part of the physical filesystem, which is why the compiler can run and build inside
it. `File::isTemporary()` and `FilePath::isTemporary()` answer whether a file sits there (i.e.
whether the system may reclaim it); they say nothing about how to create or write it.

The key design principle is that `File` provides the same operations regardless of which type of file it represents, creating a seamless experience for file manipulation.

## Core Components

### File Class
The `File` class can represent both **files** and **directories**. It provides:
- Unified access to content via `base::SharedView` objects
- Content reading/writing operations
- Directory listing capabilities

### FileManager Class
The `FileManager` provides static factory methods and utilities for:
- Creating files and directories of different types
- Path conversions between virtual and physical paths
- File existence checks and deletion operations
- Managing file operations across different filesystem types

### FilePath Class
The `FilePath` class provides a safe wrapper around `std::filesystem::path` with enhanced functionality for different filesystem types:
- **Type-aware paths**: Automatically detects and tracks whether a path is Physical, Virtual or Relative
- **Safe path operations**: Provides path manipulation without dangerous canonicalization
- **Cross-filesystem conversion**: Convert between virtual and physical path representations
- **Unified interface**: Same API regardless of the underlying path type

```cpp
#include <filesystem/file_path.hpp>

// Create different types of paths
fs::FilePath physical_path("/home/user/file.txt");
fs::FilePath virtual_path("vfs:/project/source.cpp");

// Convert between path types
auto vfs_path = physical_path.toVirtualPath();
auto real_path = virtual_path.toPhysicalPath();
auto joined = physical_path.join("subfolder/file.txt");

// Type checking
if (path.isVirtual()) {
    // Handle virtual path
} else if (path.isPhysical()) {
    // Handle physical path
}
```

## Failures Are Results

Every operation that touches the disk can fail for reasons outside the program - a missing file,
no permission, a full disk. Such an operation reports the failure in its result
(`std::expected<T, std::string>`, with the reason), and the caller decides what it means. What is
on disk is asked with `FilePath::entryKind()`, which reports a symbolic link as a link, or
`FilePath::targetKind()`, which follows it. Both can answer `EntryKind::Unknown` - the path
cannot be checked - and each caller decides what that means: code about to open the path can go
on and let the operation report why, code deciding whether it may remove something leaves it
alone. Where a failure really is a broken invariant - e.g. scratch space a test
needs - `base::valueOrPanic` gives up on it, visibly at the call site:

```cpp
auto dir = base::valueOrPanic(fs::FileManager::createRandomTempDirectory(), "test scratch space");
```

Only misuse, such as a virtual path where a physical one is required, panics on its own. Virtual
files live in memory, so creating them cannot fail for environmental reasons.

## Atomic Writes

`fs::AtomicFile` replaces a file so that a reader sees either the previous file or the new one,
never a part of it. The file is written under a temporary name in the same folder - by this
program, or by a tool such as a linker - and `commit()` renames it into place; `discard()` gives
the write up and keeps the previous file. Every `AtomicFile` ends in one of the two - one dropped
without either is a bug and panics:

```cpp
auto output = fs::AtomicFile::begin(target, temp);  // both in one folder
if (!runLinker("-o", output.tempPath())) {
    std::ignore = std::move(output).discard();
    return BAD;
}
auto committed = std::move(output).commit();
```

`fs::writeFileAtomically(target, temp, content)` does the same for content already in memory.
The caller picks the temporary name, so that it can recognise a temporary file a killed process
left behind; the artifacts cache does this for every file it writes (see
`artifacts::FileArtifact::write`). Nothing is synced to the disk: this guards against other
processes and failed writes, not against a power loss.

## Symbolic Links

- `FilePath::entryKind()` reports a link as `EntryKind::Symlink`; `FilePath::targetKind()`
  follows it. Folders on the way are followed by both.
- `AtomicFile` works in a folder reached through links: the file and its temporary file are in
  one folder either way. A target that is itself a link is replaced by the rename, never written
  through.
- `FileManager::removeEntry` removes a link itself, never what it points to.
- Which links the artifacts cache follows is its own rule: see
  `artifacts::ArtifactCollection::OWNED_LIST_FILE`.

## Virtual Filesystem Usage

The Virtual Filesystem (VFS) is particularly useful for scenarios where you need a legitimate filesystem that can handle queries and modifications without touching the actual disk:

```cpp
#include <filesystem/file.hpp>

// Create a virtual root directory
auto virtual_root = fs::FileManager::createRandomVirtualDirectory();

// Add a file at a specific path within the virtual filesystem
auto config_file = base::valueOrPanic(virtual_root.createSubFile(
    "debug=true\nversion=1.0",
    "config.txt"
));

// Read the file content at any time
auto content = base::valueOrPanic(config_file.getContent());
std::cout << "Config: " << content.view().stringView() << std::endl;

// Modify the file content at any time; a failed write is reported, not thrown
if (auto written = config_file.writeToFile("debug=false\nversion=1.1"); !written)
    std::cerr << "Write failed: " << written.error() << std::endl;

// Filesystem structure
auto files = base::valueOrPanic(virtual_root.listFilePaths());
for (const auto& file : files) {
    std::cout << "Found file: " << file.name() << std::endl;
}
```

### Key VFS Capabilities:
1. **Create virtual root**: Establish a virtual filesystem root
2. **Add files at specific paths**: Place files exactly where needed in the virtual structure
4. **Modify file content**: Update file contents dynamically
5. **Legitimate filesystem operations**: The VFS supports real filesystem queries and operations

## Path Conversion Utilities

The `FileManager` provides crucial path conversion functions for bridging physical and virtual filesystems:

### toVirtualPath()
Converts a physical filesystem path to a virtual path by prefixing with the VFS root:

```cpp
// Convert physical path to virtual path
std::filesystem::path physical_path = "/home/user/source.cpp";
auto virtual_path = physical_path.toVirtualPath();
// Result: "vfs:/home/user/source.cpp"
```

### fromVirtualPath()
Converts a virtual path back to a physical path by removing the VFS root prefix:

```cpp
// Convert virtual path back to physical path
std::filesystem::path virtual_path = "vfs:/home/user/source.cpp";
auto physical_path = virtual_path.toPhysicalPath();
// Result: "/home/user/source.cpp"
```

### Usage Example
These conversions are particularly useful when you need to map between real files and their virtual representations:

```cpp
// Start with a physical file; creation can fail (permissions, a full disk), so it returns
// `std::expected` with the reason
auto created = fs::FileManager::createPhysicalFile("./test.txt", "original content");
if (!created) {
    std::cerr << "Cannot create the file: " << created.error() << std::endl;
    return;
}
auto physical_file = *created;

// Copy physical file content to virtual filesystem
auto physical_content = physical_file.getContent();
if (!physical_content) {
    std::cerr << "Cannot read the file: " << physical_content.error() << std::endl;
    return;
}
auto content_string = physical_content->view().stringView();
auto virtual_file = fs::FileManager::createVirtualFile(physical_file.getPath(.toVirtualPath()), content_string);

// Now both files exist independently - physical and virtual
```

## File vs FileManager Separation

The design separates concerns between:

- **File**: Represents a specific file or directory and provides instance methods for content access, metadata, and file-specific operations
- **FileManager**: Provides static factory methods and utilities for creating, managing, and converting between different file types

This separation ensures that:
- File objects focus on representing and accessing individual files
- FileManager handles cross-cutting concerns like creation, conversion, and filesystem-wide operations
- The API remains clean and intuitive for different use cases

## Example: Complete Virtual Filesystem Workflow

```cpp
// Create virtual filesystem
auto vfs_root = fs::FileManager::createRandomVirtualDirectory();

// Create nested directory structure
auto src_dir = base::valueOrPanic(vfs_root.createSubDirectory("src"));
auto main_file = base::valueOrPanic(src_dir.createSubFile(
    "#include <iostream>\nint main() { return 0; }",
    "main.cpp"
));

// Query and modify
auto files = base::valueOrPanic(src_dir.listFilePaths());
if (auto written = main_file.writeToFile("#include <iostream>\n\nint main() {\n    std::cout << \"Hello!\";\n    return 0;\n}"); !written)
    std::cerr << "Write failed: " << written.error() << std::endl;

// Access content
auto updated_content = base::valueOrPanic(main_file.getContent());
std::cout << "Updated source:\n" << updated_content.view().stringView() << std::endl;
```

This module provides the foundation for all file operations within Duckling, ensuring consistent behavior across different file types while maintaining the flexibility needed for compiler operations.
