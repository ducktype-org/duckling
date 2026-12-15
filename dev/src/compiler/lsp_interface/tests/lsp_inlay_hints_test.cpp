// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "test_utils.hpp"

#include <lsp_interface/compiler.hpp>

#include <base/str/str_utils.hpp>

#include <tester/tester.hpp>

#include <string>
#include <variant>

namespace {
	using duck_ls_test::CompilerUnderTest;

	/**
	 * @brief A program that compiles without the standard library.
	 *
	 * The tests expect hints at fixed line and column numbers (from zero) in it, so adding or
	 * removing a line here means updating them. The comment on line 6 holds characters of two,
	 * three and four UTF-8 bytes, so the hints below it only land right if offsets are counted
	 * in code points.
	 */
	constexpr std::string_view PROGRAM
	    = "fun add(a: i64, b: i64) -> i64 = {\n"   // 0
	      "    var sum = a + b;\n"                 // 1
	      "    return sum;\n"                      // 2
	      "}\n"                                    // 3
	      "\n"                                     // 4
	      "fun main() -> i64 = {\n"                // 5
	      "    # źółć € 😀\n"                      // 6
	      "    var typed: i64 = 1;\n"              // 7
	      "    let flag = true;\n"                 // 8
	      "    var b = {\n"                        // 9
	      "        var y = typed + 2i64;\n"        // 10
	      "        y * 2i64\n"                     // 11
	      "    };\n"                               // 12
	      "    if (flag) return add(b, typed);\n"  // 13
	      "    return 0i64;\n"                     // 14
	      "}\n";                                   // 15

	/// A range that covers the whole of every program here: an end past the last line means
	/// the end of the file.
	constexpr lsp::Range WHOLE_FILE{
		.start = { .line = 0, .character = 0 },
		.end   = { .line = 1'000, .character = 0 },
	};
}

class LspInlayHintsTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS LspInlayHintsTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(programCompilesTest);
		TESTER_ADD_TEST(typesOfUntypedVariablesTest);
		TESTER_ADD_TEST(onlyTheRequestedRangeTest);
		TESTER_ADD_TEST(multiByteOnTheSameLineTest);
		TESTER_ADD_TEST(closedDocumentTest);
		TESTER_ADD_TEST(brokenFileTest);
		TESTER_ADD_TEST(unknownTypeTest);
	}

protected:
	void beforeAll() override { duck_ls_test::setUpCompilerGlobals(); }

private:
	/**
	 * @brief Writes `program` as `pkg/pkg.dk` of a fresh workspace and opens it.
	 */
	lsp::Uri openProgram(
		duck_ls_test::VfsWorkspace& workspace,
		CompilerUnderTest&          under_test,
		std::string_view            program = PROGRAM
	) {
		workspace.add("pkg/pkg.dk", program);
		under_test.compiler.addWorkspace(workspace.uriOf());

		auto uri = workspace.uriOf("pkg/pkg.dk");
		under_test.compiler.openDocument(uri, "duckling", 1, program);
		return uri;
	}

	/**
	 * @brief The hints for `range`, one `line:character label` per line, in the order the
	 * server sent them; `<null>` for a null result.
	 */
	std::string hintsAsText(
		CompilerUnderTest& under_test, const lsp::Uri& uri, const lsp::Range& range
	) {
		const auto result = under_test.compiler.inlayHints(uri, range);
		if (result.isNull()) return "<null>";

		std::string text;
		for (const auto& hint: result.value()) {
			const auto* label = std::get_if<std::string>(&hint.label);
			text += base::strConcat(
				std::to_string(hint.position.line),
				":",
				std::to_string(hint.position.character),
				" ",
				label != nullptr ? *label : "<a label that is not a string>",
				"\n"
			);
		}
		return text;
	}

	void assertHints(
		CompilerUnderTest& under_test,
		const lsp::Uri&    uri,
		const lsp::Range&  range,
		std::string_view   expected
	) {
		const auto actual = hintsAsText(under_test, uri, range);
		assertTrue(
			actual == expected, base::strConcat("Expected the hints:\n", expected, "got:\n", actual)
		);
	}

	/**
	 * @brief The program the other tests use compiles, so a failure elsewhere is about the
	 * hints and not about the program.
	 */
	void programCompilesTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_compiles_ws");
		CompilerUnderTest          under_test{ duck_ls_test::VfsWorkspace::vfs() };
		auto                       uri = openProgram(workspace, under_test);

		under_test.compiler.publishDiagnostics(uri);
		assertTrue(under_test.session.noErrors(uri), "PROGRAM must compile without errors");
	}

	/**
	 * @brief Every variable declared without a type gets one hint right after its name, in a
	 * block too, and one with a type gets none.
	 */
	void typesOfUntypedVariablesTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_types_ws");
		CompilerUnderTest          under_test{ duck_ls_test::VfsWorkspace::vfs() };
		auto                       uri = openProgram(workspace, under_test);

		assertHints(
			under_test,
			uri,
			WHOLE_FILE,
			"1:11 : i64\n"   // var sum|
			"8:12 : bool\n"  // let flag|, below the emoji line
			"9:9 : i64\n"    // var b|, a block
			"10:13 : i64\n"  // var y|, inside the block
		);
	}

	/**
	 * @brief Only the variables whose names are in the requested range get hints, even when
	 * the declaration around them starts in the range.
	 */
	void onlyTheRequestedRangeTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_range_ws");
		CompilerUnderTest          under_test{ duck_ls_test::VfsWorkspace::vfs() };
		auto                       uri = openProgram(workspace, under_test);

		constexpr lsp::Range LINES_7_TO_9{
			.start = { .line = 7, .character = 0 },
			.end   = { .line = 10, .character = 0 },
		};
		assertHints(under_test, uri, LINES_7_TO_9, "8:12 : bool\n9:9 : i64\n");
	}

	/**
	 * @brief Characters before a name on its own line, including one of two UTF-16 units.
	 */
	void multiByteOnTheSameLineTest() {
		constexpr std::string_view SAME_LINE_PROGRAM
		    = "fun main() -> i64 = {\n"
		      "    var x: i64 = 1;\n"
		      "    var s: str = \"ź😀\"; var y = x;\n"  // y ends at UTF-16 column 29
		      "    return y;\n"
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_same_line_ws");
		CompilerUnderTest          under_test{ duck_ls_test::VfsWorkspace::vfs() };
		auto                       uri = openProgram(workspace, under_test, SAME_LINE_PROGRAM);

		assertHints(under_test, uri, WHOLE_FILE, "2:29 : i64\n");
	}

	/**
	 * @brief A closed document gets no hints: its text on disk may differ from what the editor
	 * last showed.
	 */
	void closedDocumentTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_closed_ws");
		CompilerUnderTest          under_test{ duck_ls_test::VfsWorkspace::vfs() };
		auto                       uri = openProgram(workspace, under_test);

		assertTrue(under_test.compiler.closeDocument(uri).isOk(), "The document must close");
		assertHints(under_test, uri, WHOLE_FILE, "<null>");
	}

	/**
	 * @brief A file that does not parse gets no hints, and the server keeps working.
	 */
	void brokenFileTest() {
		constexpr std::string_view BROKEN = "fun main() -> i64 = {\n    var x = ;\n}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_broken_ws");
		CompilerUnderTest          under_test{ duck_ls_test::VfsWorkspace::vfs() };
		auto                       uri = openProgram(workspace, under_test, BROKEN);

		assertHints(under_test, uri, WHOLE_FILE, "");
	}

	/**
	 * @brief A variable whose type HELIOS cannot work out gets no hint, and the other variables
	 * still get theirs.
	 */
	void unknownTypeTest() {
		constexpr std::string_view UNKNOWN_TYPE_PROGRAM
		    = "fun main() -> i64 = {\n"
		      "    var ok = 1i64;\n"
		      "    var bad = missing;\n"  // `missing` is not declared anywhere
		      "    return ok;\n"
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_unknown_type_ws");
		CompilerUnderTest          under_test{ duck_ls_test::VfsWorkspace::vfs() };
		auto                       uri = openProgram(workspace, under_test, UNKNOWN_TYPE_PROGRAM);

		assertHints(under_test, uri, WHOLE_FILE, "1:10 : i64\n");
	}
};

TESTER_COMMON_MAIN("/src/compiler/lsp_interface/tests/");
