function(add_to_coverage target)
	if(ENABLE_COVERAGE)
		add_dependencies(build_all_coverage_targets ${target})
	endif()
endfunction()

set(COVERAGE_OPT_LEVEL "" CACHE STRING "Optimisation level of coverage builds (0-3); empty keeps the build type's own")

if(ENABLE_COVERAGE)
	# Coverage is clang source-based coverage with single-byte counters, which need clang 23.
	set(COVERAGE_MIN_CLANG_VERSION 23)
	if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR CMAKE_CXX_COMPILER_VERSION VERSION_LESS COVERAGE_MIN_CLANG_VERSION)
		message(FATAL_ERROR "Coverage needs clang ${COVERAGE_MIN_CLANG_VERSION} or newer, "
			"got ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
	endif()

	string(REGEX MATCH "^[0-9]+" CLANG_MAJOR_VERSION "${CMAKE_CXX_COMPILER_VERSION}")

	# The profile runtime is packaged apart from clang, so check that it links. Not cached, so
	# that installing it is enough for the next configure.
	include(CheckCXXSourceCompiles)
	unset(COVERAGE_PROFILE_RUNTIME_LINKS CACHE)
	set(CMAKE_REQUIRED_FLAGS -fprofile-instr-generate)
	set(CMAKE_REQUIRED_LINK_OPTIONS -fprofile-instr-generate)
	set(CMAKE_REQUIRED_QUIET ON)
	check_cxx_source_compiles("int main() { return 0; }" COVERAGE_PROFILE_RUNTIME_LINKS)
	unset(CMAKE_REQUIRED_FLAGS)
	unset(CMAKE_REQUIRED_LINK_OPTIONS)
	unset(CMAKE_REQUIRED_QUIET)
	if(NOT COVERAGE_PROFILE_RUNTIME_LINKS)
		message(FATAL_ERROR "Coverage needs clang's profile runtime, which ${CMAKE_CXX_COMPILER} cannot link. "
			"Install libclang-rt-${CLANG_MAJOR_VERSION}-dev on Debian/Ubuntu or compiler-rt on Arch; "
			"Homebrew's llvm includes it.")
	endif()

	# Compile options come after the build type's flags, so this level wins.
	if(NOT COVERAGE_OPT_LEVEL STREQUAL "")
		add_compile_options(-O${COVERAGE_OPT_LEVEL})
	endif()

	# Counters are inserted from the AST, so the report stays exact at any optimisation level.
	# %8m merges every run of a binary into at most 8 files, so many concurrent duckc processes
	# do not each leave a profile behind.
	# Single-byte counters only record whether a region ran, which is all the report needs, and
	# multithreaded code does not contend on them.
	set(COVERAGE_PROFILE_DIR "${CMAKE_BINARY_DIR}/profraw")
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fprofile-instr-generate=${COVERAGE_PROFILE_DIR}/%8m.profraw -fcoverage-mapping")
	# A compile option, not in CMAKE_CXX_FLAGS: those reach the link, where clang ignores -mllvm
	# with a warning. SHELL: keeps the pair together through CMake's de-duplication of options.
	add_compile_options("SHELL:-mllvm -enable-single-byte-coverage=true")
	add_link_options(-fprofile-instr-generate)

	get_filename_component(CLANG_BIN_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
	find_program(LLVM_PROFDATA NAMES llvm-profdata-${CLANG_MAJOR_VERSION} llvm-profdata HINTS ${CLANG_BIN_DIR} REQUIRED)
	find_program(LLVM_COV NAMES llvm-cov-${CLANG_MAJOR_VERSION} llvm-cov HINTS ${CLANG_BIN_DIR} REQUIRED)
	find_program(GENHTML genhtml REQUIRED)

	add_custom_target(build_all_coverage_targets)

	add_custom_target(coverage_reset
		COMMAND ${CMAKE_COMMAND} -E rm -rf ${COVERAGE_PROFILE_DIR} ${CMAKE_BINARY_DIR}/coverage.profdata
		VERBATIM
	)

	add_custom_target(coverage
		COMMAND /usr/bin/env python3 ${CMAKE_SOURCE_DIR}/scripts/cmake/llvm_coverage.py
		--llvm-profdata ${LLVM_PROFDATA}
		--llvm-cov ${LLVM_COV}
		--profile-dir ${COVERAGE_PROFILE_DIR}
		--compile-commands ${CMAKE_BINARY_DIR}/compile_commands.json
		--exclude
		"docs"
		"integration_tests"
		"scripts"
		"/tests/"
		"/playground/"
		"${CMAKE_BINARY_DIR}"
		-o coverage.info

		COMMAND ${GENHTML} --demangle-cpp -o coverage coverage.info --ignore-errors inconsistent

		WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
		VERBATIM
	)
	add_dependencies(coverage build_all_coverage_targets)
endif()

# The "--fair-sched=yes" option is used in VM debugger tests to speed up the tests,
# for more info see dev/src/vm/tests/api/debug/debugger_infinite_test.cpp
set(MEMORYCHECK_COMMAND_OPTIONS "--error-exitcode=1 --leak-check=full --fair-sched=yes")

include(CTest)
enable_testing()

# Common functions:
function(duck_add_test_custom test_pack test_name test_source)
	set(multiValueArgs USES INCLUDE)
	cmake_parse_arguments(duck_add_test_custom "" "" "${multiValueArgs}" ${ARGN})

	# Checks if USES is used with 0 or more arguments
	if((NOT duck_add_test_custom_USES) AND(NOT("USES" IN_LIST duck_add_test_custom_KEYWORDS_MISSING_VALUES)))
		message(FATAL_ERROR "duck_add_test_custom lacks uses argument")
	endif()

	add_executable(${test_name} ${CMAKE_CURRENT_LIST_DIR}/${test_source})
	target_link_libraries(${test_name} Tester ${duck_add_test_custom_USES})
	target_include_directories(${test_name} PUBLIC ${duck_add_test_custom_INCLUDE})

	# Some symbols that are necessary for the JIT to work have to be looked up in the executor process's
	# dynamic symbol table, and this flag makes all symbols exported to the dynamic symbol table.
	# This also applies to test suites, as they introduce additional symbols.
	if(JIT_ENABLED)
		target_link_options(${test_name} PRIVATE -Wl,--export-dynamic)
	endif()

	add_test(NAME "${test_name}" COMMAND ${test_name})

	# It is needed in case tests are run on multiple threads.
	set_target_properties(${test_name} PROPERTIES DEPENDS build_${test_pack}_tests)
	set_target_properties(${test_name} PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY ${TEST_OUTPUT_DIRECTORY}
	)
	add_dependencies(build_${test_pack}_tests ${test_name})
	set_property(TEST "${test_name}" PROPERTY LABELS "${test_pack}")

	set_target_properties(${test_name} PROPERTIES EXCLUDE_FROM_ALL true)
	add_to_coverage(${test_name})
endfunction()

function(duck_add_test test_pack test_base_name test_user_source)
	set(test_name ${test_base_name}_test)
	set(test_source tests/${test_name}.cpp)

	if(${test_source} STREQUAL ${test_user_source})
		duck_add_test_custom(${test_pack} ${test_name} ${test_source} ${ARGN})
	else()
		message(FATAL_ERROR "Test `${test_base_name}` source file should be `${test_source}` but is `${test_user_source}`")
	endif()
endfunction()

add_custom_target(build_all_tests)

function(add_custom_test_pack NAME)
	set(BUILD_PACK_TARGET "build_${NAME}_tests")
	add_custom_target("${BUILD_PACK_TARGET}")
	add_test(NAME ${BUILD_PACK_TARGET} COMMAND "${CMAKE_COMMAND}" --build ${CMAKE_BINARY_DIR} --target ${BUILD_PACK_TARGET} -j ${CMAKE_BUILD_PARALLEL_LEVEL})
	set_property(TEST ${BUILD_PACK_TARGET} PROPERTY LABELS "${NAME}")
	# Every build pack drives the build tool in ${CMAKE_BINARY_DIR}. Two build
	# tools in one build tree race on the generated files and on the dependency
	# log, so ask ctest to run at most one build pack at a time.
	set_property(TEST ${BUILD_PACK_TARGET} PROPERTY RESOURCE_LOCK "duckling_build_tree")

	add_dependencies(build_all_tests ${BUILD_PACK_TARGET})
endfunction()
