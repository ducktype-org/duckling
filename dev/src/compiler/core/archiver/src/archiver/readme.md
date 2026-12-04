# Archiver

Bundles a list of object file artifacts into a single static library (`.a`).
Used by the driver when a task selects `strategy: "lib"`, and for the
standard library archives.

By default `createArchive` writes the archive **in-process** with LLVM's
archive writer (`llvm::writeArchive`): the host's archive format, a symbol
table, and deterministic members (zeroed timestamps, uid and gid), so the
same objects always give the same bytes. Members are stored under their file
name only.

`ArchivingOptions::bundled_archives` lists other static libraries whose
**members** are copied into the output, so the result does not need to be
linked against them. Duplicate member names are kept, which linkers accept.
In a `compile_packages` manifest this is `archive_options.bundle`; it also
bundles the standard library archives unless the standard library is
disabled.

When `ArchivingOptions::archiver_path` is set, an external tool is used
instead:

```
<archiver> rcs <output.a> <input1.o> <input2.o> ...
```

An external `ar` stores another `.a` as one opaque member instead of
unpacking it, so bundling is rejected in that mode.

The output `.a` is **deleted first** if it already exists, so the archive is
always built fresh and never inherits stale members from a previous run.

## Notes for callers

- `inputs` are object files. Static libraries go into `bundled_archives`.
- `createArchive` is a leaf operation: it does not register any query
  side inputs.
