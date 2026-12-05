add_library(Archiver
	src/archiver/archive.cpp
)

target_include_directories(Archiver PRIVATE ${LLVM_INCLUDE_DIRS})
duck_llvm_libs(llvm_libs
	Object
	Support)
target_link_libraries(Archiver ${llvm_libs})

make_module(Archiver USES Base SystemCommand HELIOS Artifacts Logger GlobalState CompilerTimeStats llvm_helpers)
