// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "test_utils.hpp"

#include <driver/initialize.hpp>
#include <driver/standard_library/standard_library.hpp>
#include <frontend/packages/standard_packages.hpp>
#include <global_state/packages.hpp>
#include <lsp_interface/compiler.hpp>
#include <lsp_interface/files_cache.hpp>
#include <lsp_interface/server_session.hpp>

#include <base/str/str_utils.hpp>

#include <tester/tester.hpp>

#include <algorithm>
#include <string>

class LspCompilerTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS LspCompilerTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(initializeAddsStdPackagesTest);
		TESTER_ADD_TEST(loadedPackageDependsOnStdTest);
		TESTER_ADD_TEST(stdTypesDiagnosticsTest);
		TESTER_ADD_TEST(reloadedStdPackageKeepsItsIdTest);
		TESTER_ADD_TEST(semanticErrorRangeInUtf16Test);
		TESTER_ADD_TEST(decodeErrorRangeAtFileStartTest);
		TESTER_ADD_TEST(forLoopVariableInlayHintsTest);
		// @TODO: #4032 Restore this test once the compile-time DVM no longer reuses code lowered
		// before a reload. It crashes intermittently on the dangling types that code returns.
		// TESTER_ADD_TEST(reloadingStdUsedByLoadedPackageTest);
	}

protected:
	void beforeAll() override {
		compiler::driver::initializeGlobalLogger();
		assertTrue(compiler.initialize().isOk(), "The compiler must initialize");
	}

private:
	duck_ls_test::StringStream      stream{ "" };
	lsp::ServerEndpoint             endpoint{ stream };
	duck_ls_test::CollectingSession session{ base::Ref<lsp::ServerEndpoint>(&endpoint) };
	duck_ls::FilesCache             files{ duck_ls_test::VfsWorkspace::vfs() };
	duck_ls::Compiler               compiler{
		base::Ref<duck_ls::ServerSession>(&session),
		base::Ref<duck_ls::FilesCache>(&files),
		compiler::driver::CompilerModeOfOperationAndOptions::LanguageServerMode{
			.debug_options     = {},
			.execution_options = {},
			.stdlib_options
		    = { .std_lib_type = compiler::driver::options_types::StdLibOptions::DefaultStd{} },
		},
	};

	/**
	 * @brief Every standard library package is registered by the initialization.
	 */
	void initializeAddsStdPackagesTest() {
		for (const auto& std_id: compiler::frontend::packages::standardLibraryPackageIds())
			assertTrue(
				global_state::getPackageLookup(std_id).illegalAccess().has_value(),
				"Missing standard library package " + std_id.str()
			);
	}

	/**
	 * @brief A loaded package depends on every standard library package.
	 */
	void loadedPackageDependsOnStdTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_compiler_ws");
		workspace.add("pkg/pkg.dk", "fun main() -> i64 = { return 0; }\n");

		const auto package_root = workspace.pathOf("pkg");
		compiler.addWorkspace(workspace.uriOf());
		compiler.reloadPackageOwning(workspace.pathOf("pkg/pkg.dk"));

		auto package = global_state::getPackageLookup(duck_ls::packageIdForRoot(package_root))
		                   .illegalAccess();
		assertTrue(package.has_value(), "The loaded package must be registered");

		auto dependencies = global_state::getPackageInfo(package.value().illegalAccess())
		                        ->getDependencies()
		                        .illegalAccess();
		for (const auto& std_id: compiler::frontend::packages::standardLibraryPackageIds())
			assertTrue(
				std::ranges::any_of(
					dependencies,
					[&](const auto& dependency) {
						return dependency.illegalAccess().getAlias() == std_id;
					}
				),
				"Missing dependency on " + std_id.str()
			);
	}

	/**
	 * @brief Opens a package using standard library types, then edits it to call a method the
	 * standard library type does not have and back, asserting what is published each time.
	 */
	void stdTypesDiagnosticsTest() {
		constexpr auto VALID_CONTENT
		    = "import std.math;\n"
		      "fun main() -> i64 = {\n"
		      "    var m: i64 = math.abs(-1);\n"
		      "    var text: String = \"abc\".toString();\n"
		      "    var list: List[i64];\n"
		      "    list.push(1);\n"
		      "    return list.at(0);\n"
		      "}\n";
		constexpr auto INVALID_CONTENT
		    = "import std.math;\n"
		      "fun main() -> i64 = {\n"
		      "    var m: i64 = math.abs(-1);\n"
		      "    var text: String = \"abc\".toString();\n"
		      "    var list: List[i64];\n"
		      "    list.add(1);\n"
		      "    return list.at(0);\n"
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_compiler_std_ws");
		workspace.add("pkg/pkg.dk", VALID_CONTENT);
		const auto main_uri = workspace.uriOf("pkg/pkg.dk");

		compiler.addWorkspace(workspace.uriOf());
		compiler.openDocument(main_uri, "duckling", 1, VALID_CONTENT);
		compiler.publishDiagnostics(main_uri);
		assertTrue(session.noErrors(main_uri), "Using String and List[i64] must not report errors");

		assertTrue(
			compiler.updateDocument(main_uri, 2, { wholeDocument(INVALID_CONTENT) }).isOk(),
			"The change must be applied"
		);
		compiler.publishDiagnostics(main_uri);
		assertTrue(session.hasErrors(main_uri), "Calling List.add must report an error");

		assertTrue(
			compiler.updateDocument(main_uri, 3, { wholeDocument(VALID_CONTENT) }).isOk(),
			"The change must be applied"
		);
		compiler.publishDiagnostics(main_uri);
		assertTrue(session.noErrors(main_uri), "The fixed file must not report errors");
	}

	/**
	 * @brief Reloading the standard library package keeps its id and its own dependencies, and
	 * packages importing it still compile.
	 */
	void reloadedStdPackageKeepsItsIdTest() {
		auto std_path = compiler::driver::resolveStdPath(
			compiler::driver::options_types::StdLibOptions{
				.std_lib_type = compiler::driver::options_types::StdLibOptions::DefaultStd{} }
		);
		assertTrue(std_path.has_value(), "The default standard library path must resolve");

		const auto std_root = std_path.value().join(fs::FilePath("std"));
		files.addWorkspaceRoot(std_path.value());
		compiler.reloadPackageOwning(std_root.join(fs::FilePath("std.dk")));

		assertFalse(
			global_state::getPackageLookup(duck_ls::packageIdForRoot(std_root))
				.illegalAccess()
				.has_value(),
			"The standard library must not be registered as a workspace package"
		);
		auto std_package = global_state::getPackageLookup(base::StrID("std")).illegalAccess();
		assertTrue(std_package.has_value(), "The std package must stay registered");

		auto dependencies = global_state::getPackageInfo(std_package.value().illegalAccess())
		                        ->getDependencies()
		                        .illegalAccess();
		assertTrue(
			std::ranges::any_of(
				dependencies,
				[](const auto& dependency) {
					return dependency.illegalAccess().getAlias() == base::StrID("core");
				}
			),
			"The std package must keep its dependency on core"
		);

		constexpr auto CONTENT
		    = "import std.math;\n"
		      "fun main() -> i64 = {\n"
		      "    return math.abs(-1);\n"
		      "}\n";
		duck_ls_test::VfsWorkspace workspace("lsp_compiler_std_reload_ws");
		workspace.add("pkg/pkg.dk", CONTENT);
		const auto main_uri = workspace.uriOf("pkg/pkg.dk");

		compiler.addWorkspace(workspace.uriOf());
		compiler.openDocument(main_uri, "duckling", 1, CONTENT);
		compiler.publishDiagnostics(main_uri);
		assertTrue(session.noErrors(main_uri), "Using std after its reload must not report errors");
	}

	/**
	 * @brief Reloading the standard library after a loaded package compiled against it, and then
	 * publishing diagnostics of every tracked package, reports no errors.
	 */
	void reloadingStdUsedByLoadedPackageTest() {
		constexpr auto CONTENT
		    = "import std.math;\n"
		      "fun main() -> i64 = {\n"
		      "    return math.abs(-1);\n"
		      "}\n";
		duck_ls_test::VfsWorkspace workspace("lsp_compiler_std_reload_after_use_ws");
		workspace.add("pkg/pkg.dk", CONTENT);
		const auto main_uri = workspace.uriOf("pkg/pkg.dk");

		compiler.addWorkspace(workspace.uriOf());
		compiler.openDocument(main_uri, "duckling", 1, CONTENT);
		compiler.publishDiagnostics(main_uri);
		assertTrue(session.noErrors(main_uri), "Using std before its reload must not report errors");

		auto std_path = compiler::driver::resolveStdPath(
			compiler::driver::options_types::StdLibOptions{
				.std_lib_type = compiler::driver::options_types::StdLibOptions::DefaultStd{} }
		);
		assertTrue(std_path.has_value(), "The default standard library path must resolve");

		files.addWorkspaceRoot(std_path.value());
		compiler.reloadPackageOwning(
			std_path.value().join(fs::FilePath("std")).join(fs::FilePath("std.dk"))
		);
		compiler.publishDiagnostics({});
		assertTrue(session.noErrors(main_uri), "Using std after its reload must not report errors");
	}

	/**
	 * @brief The range of an error after emoji on its line is sent in UTF-16 code units, each
	 * emoji taking two, for a diagnostic whose location is refreshed through its PST hash.
	 */
	void semanticErrorRangeInUtf16Test() {
		constexpr auto CONTENT
		    = "fun main() -> i64 = {\n"
		      "    let s = \"😀😀\"; return x;\n"
		      "}\n";
		duck_ls_test::VfsWorkspace workspace("lsp_compiler_utf16_semantic_ws");
		workspace.add("pkg/pkg.dk", CONTENT);
		const auto main_uri = workspace.uriOf("pkg/pkg.dk");

		compiler.addWorkspace(workspace.uriOf());
		compiler.openDocument(main_uri, "duckling", 1, CONTENT);
		compiler.publishDiagnostics(main_uri);

		assertTrue(session.hasErrors(main_uri), "The undefined name must report an error");
		const auto& range = session.pushed.at(main_uri).front().range;
		assertTrue(
			range.start.line == 1 && range.start.character == 27 && range.end.line == 1
		        && range.end.character == 28,
			"The range must be 1:27-1:28 in UTF-16 code units"
		);
	}

	/**
	 * @brief A UTF-8 decoding error, which names its file but no line, is published at the
	 * start of the file.
	 */
	void decodeErrorRangeAtFileStartTest() {
		constexpr auto CONTENT
		    = "fun main() -> i64 = {\n"
		      "    return 0; \xff\n"
		      "}\n";
		duck_ls_test::VfsWorkspace workspace("lsp_compiler_decode_error_ws");
		workspace.add("pkg/pkg.dk", CONTENT);
		const auto main_uri = workspace.uriOf("pkg/pkg.dk");

		compiler.addWorkspace(workspace.uriOf());
		compiler.openDocument(main_uri, "duckling", 1, CONTENT);
		compiler.publishDiagnostics(main_uri);

		assertTrue(session.hasErrors(main_uri), "The invalid byte must report an error");
		assertTrue(
			std::ranges::all_of(
				session.pushed.at(main_uri),
				[](const lsp::Diagnostic& diagnostic) { return diagnostic.range.end.line <= 2; }
			),
			"Every range must lie within the file"
		);
	}

	/**
	 * @brief A change replacing the whole buffer with `text`.
	 */
	lsp::TextDocumentContentChangeEvent wholeDocument(std::string text) {
		return lsp::TextDocumentContentChangeWholeDocument{ .text = std::move(text) };
	}

	/**
	 * @brief A `for` loop variable declared without a type gets an inlay hint right after its
	 * name, with `var` and with `let`, and one with a type gets none.
	 *
	 * Here and not with the other inlay hint tests, because a `for` loop needs `core`, which
	 * only this suite loads.
	 */
	void forLoopVariableInlayHintsTest() {
		constexpr auto CONTENT
			= "fun main() -> i64 = {\n"
			  "    var arr: i64[3] = [1, 2, 3];\n"
			  "    var sum: i64 = 0;\n"
			  "    for (var e in arr) sum = sum + e;\n"  // e ends at column 14
			  "    for (let f in arr) sum = sum + f;\n"  // f ends at column 14
			  "    for (var t: i64 in arr) sum = sum + t;\n"
			  "    return sum;\n"
			  "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_compiler_for_hints_ws");
		workspace.add("pkg/pkg.dk", CONTENT);
		const auto uri = workspace.uriOf("pkg/pkg.dk");

		compiler.addWorkspace(workspace.uriOf());
		compiler.openDocument(uri, "duckling", 1, CONTENT);
		compiler.publishDiagnostics(uri);
		assertTrue(session.noErrors(uri), "The program must compile without errors");

		constexpr lsp::Range WHOLE_FILE{
			.start = { .line = 0, .character = 0 },
			.end   = { .line = 1'000, .character = 0 },
		};
		const auto actual = duck_ls_test::inlayHintsAsText(compiler, uri, WHOLE_FILE);
		assertTrue(
			actual == "3:14 : i64\n4:14 : i64\n",
			base::strConcat("Expected the hints for `e` and `f`, got:\n", actual)
		);
	}
};

TESTER_COMMON_MAIN("/src/compiler/lsp_interface/tests/");
