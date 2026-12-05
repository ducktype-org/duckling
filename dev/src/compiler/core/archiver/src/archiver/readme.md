# Archiver

Bundles a list of object file artifacts into a single static library (`.a`).
Used by the driver when a task selects `strategy: "lib"`, and for the
standard library archives.

By default `createArchive` writes the archive **in-process** with LLVM's
archive writer (`llvm::writeArchive`).

`ArchivingOptions::bundled_archives` lists other static libraries whose
**members** are copied into the output, so the result does not need to be
linked against them.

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
