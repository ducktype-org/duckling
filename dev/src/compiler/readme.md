# Compiler modules

# Main compiler

Duckling compiler module.

The CLI artifact and compile-only conventions are documented in the
[compiler CLI guide](./main/readme.md).

More information about files and directories can be found in the Doxygen documentation.

# Module overview:

* [core/backends/dvm](./core/backends/dvm/README.md)
* [core/backends/llvm](./core/backends/llvm/README.md)
* [core/frontend](./core/frontend/readme.md)
* [core/helios](./core/helios/readme.md) <!-- subpage -->
* [core/lir](./core/lir/README.md)
* [core/mir](./core/mir/readme.md) <!-- subpage -->
* [element_class_hierarchy](./core/frontend/pst_parser/element_class_hierarchy.md)
* [core/frontend/pst_parser](./core/frontend/pst_parser/readme.md) <!-- subpage -->
* [core/typesystem](./core/typesystem/readme.md)
* [driver](./driver/driver/readme.md)
* [repl](./repl/readme.md)
* [duckling_snippets](./duckling_snippets/readme.md)
* [lsp_interface](./lsp_interface/README.md)

# Some strange names:

* **TPC** - token parser core
* **FQN, FQNL** - fully qualified name, fully qualified name lookup
* **QN, QNL** - qualified name, qualified name lookup
* **UN, UNL** - unqualified name, unqualified name lookup
* **StrID** - string-ids used to represent strings in most of compiler
* **RawView** - non-owning view on array of bytes
