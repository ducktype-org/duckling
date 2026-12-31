// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "test_utils.hpp"

#include <lsp_interface/compiler.hpp>

#include <base/str/str_utils.hpp>

#include <tester/tester.hpp>

#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
	using duck_ls_test::CompilerUnderTest;

	/**
	 * @brief A program the tests below share.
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
		TESTER_ADD_TEST(constantsTest);
		TESTER_ADD_TEST(returnTypesTest);
		TESTER_ADD_TEST(templatesTest);
		TESTER_ADD_TEST(forLoopVariablesTest);
		TESTER_ADD_TEST(textEditsTest);
		TESTER_ADD_TEST(parameterNamesTest);
		TESTER_ADD_TEST(parameterNameEditsTest);
		TESTER_ADD_TEST(hiddenParameterNamesTest);
	}

protected:
	void beforeAll() override {
		duck_ls_test::setUpCompilerGlobals();
		assertTrue(under_test.compiler.initialize().isOk(), "The compiler must initialize");
	}

private:
	// Shared by all tests, with the standard library, which a `for` loop needs.
	CompilerUnderTest under_test{
		duck_ls_test::VfsWorkspace::vfs(),
		{
			.debug_options     = {},
			.execution_options = {},
			.stdlib_options
		    = { .std_lib_type = compiler::driver::options_types::StdLibOptions::DefaultStd{} },
		},
	};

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
	 * @brief Asserts that the hints for `range` are `expected`: one `line:character label` per
	 * line, in the order the server sent them, or `<null>` for a null result.
	 */
	void assertHints(
		CompilerUnderTest& under_test,
		const lsp::Uri&    uri,
		const lsp::Range&  range,
		std::string_view   expected
	) {
		const auto  result = under_test.compiler.inlayHints(uri, range);
		std::string text   = result.isNull() ? "<null>" : "";

		if (!result.isNull()) {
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
		}

		assertTrue(
			text == expected, base::strConcat("Expected the hints:\n", expected, "got:\n", text)
		);
	}

	/**
	 * @brief `program` with the text edits of `hints` applied from the last to the first, so
	 * that each insertion leaves the positions of the edits before it unchanged.
	 */
	std::string withEdits(std::string_view program, const std::vector<lsp::InlayHint>& hints) {
		std::vector<std::string> lines;
		for (std::string_view rest = program; !rest.empty();) {
			const auto end = rest.find('\n') + 1;
			lines.emplace_back(rest.substr(0, end));
			rest.remove_prefix(end);
		}

		for (const auto& hint: std::views::reverse(hints)) {
			assertTrue(hint.textEdits.has_value(), "Every hint must have a text edit");
			for (const auto& edit: std::views::reverse(hint.textEdits.value()))
				lines.at(edit.range.start.line).insert(edit.range.start.character, edit.newText);
		}

		std::string edited;
		for (const auto& line: lines) edited += line;
		return edited;
	}

	/**
	 * @brief The program the other tests use compiles, so a failure elsewhere is about the
	 * hints and not about the program.
	 */
	void programCompilesTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_compiles_ws");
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
		auto                       uri = openProgram(workspace, under_test);

		assertHints(
			under_test,
			uri,
			WHOLE_FILE,
			"1:11 : i64\n"   // var sum|
			"8:12 : bool\n"  // let flag|, below the emoji line
			"9:9 : i64\n"    // var b|, a block
			"10:13 : i64\n"  // var y|, inside the block
			"13:25 a =\n"    // add(|b, typed)
			"13:28 b =\n"    // add(b, |typed)
		);
	}

	/**
	 * @brief Only the variables whose names are in the requested range get hints, even when
	 * the declaration around them starts in the range.
	 */
	void onlyTheRequestedRangeTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_range_ws");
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
		auto                       uri = openProgram(workspace, under_test, SAME_LINE_PROGRAM);

		assertHints(under_test, uri, WHOLE_FILE, "2:29 : i64\n");
	}

	/**
	 * @brief A closed document gets no hints: its text on disk may differ from what the editor
	 * last showed.
	 */
	void closedDocumentTest() {
		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_closed_ws");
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
		auto                       uri = openProgram(workspace, under_test, UNKNOWN_TYPE_PROGRAM);

		assertHints(under_test, uri, WHOLE_FILE, "1:10 : i64\n");
	}

	/**
	 * @brief A constant declared without a type gets a hint right after its name, and one with
	 * a type gets none.
	 */
	void constantsTest() {
		constexpr std::string_view CONST_PROGRAM
		    = "const LIMIT = 10;\n"  // LIMIT ends at column 11
		      "const TYPED: i64 = 20;\n"
		      "fun main() -> i64 = LIMIT + TYPED;\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_const_ws");
		auto                       uri = openProgram(workspace, under_test, CONST_PROGRAM);

		under_test.compiler.publishDiagnostics(uri);
		assertTrue(under_test.session.noErrors(uri), "CONST_PROGRAM must compile without errors");
		assertHints(under_test, uri, WHOLE_FILE, "0:11 : i64\n");
	}

	/**
	 * @brief A function or a method declared without `-> T` gets its return type right after
	 * its parameters: `()` when it returns nothing, and `i64` for the global `main`. One with
	 * `-> T` gets none.
	 */
	void returnTypesTest() {
		constexpr std::string_view RETURN_PROGRAM
		    = "fun twice(n: i64) = n * 2;\n"  // `)` ends at column 17
		      "fun record(n: i64) = {\n"      // `)` ends at column 18, returns nothing
		      "    var kept: i64 = n;\n"
		      "}\n"
		      "fun typed(n: i64) -> i64 = n;\n"
		      "class Counter {\n"
		      "    count: i64 = 0;\n"
		      "    fun get() = count;\n"  // `)` ends at column 13
		      "}\n"
		      "fun main() = {\n"          // `)` ends at column 10
		      "    record(1);\n"
		      "    return twice(2) + typed(3) + Counter(4).get();\n"
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_return_ws");
		auto                       uri = openProgram(workspace, under_test, RETURN_PROGRAM);

		under_test.compiler.publishDiagnostics(uri);
		assertTrue(under_test.session.noErrors(uri), "RETURN_PROGRAM must compile without errors");
		assertHints(
			under_test,
			uri,
			WHOLE_FILE,
			"0:17 -> i64\n"    // twice
			"1:18 -> ()\n"     // record
			"7:13 -> i64\n"    // get
			"9:10 -> i64\n"    // main
			"10:11 n =\n"      // record(|1)
			"11:17 n =\n"      // twice(|2)
			"11:28 n =\n"      // typed(|3)
			"11:41 count =\n"  // Counter(|4), the constructor HELIOS adds
		);
	}

	/**
	 * @brief Declarations inside templates get no hints, and asking for hints does not make
	 * HELIOS log errors about them. The code that uses the templates still gets its hints.
	 */
	void templatesTest() {
		constexpr std::string_view TEMPLATE_PROGRAM
		    = "template(T: type)\n"
		      "fun same(x: T) = x;\n"
		      "template(T: type)\n"
		      "fun withLocal(x: T) = {\n"
		      "    var local = 3;\n"
		      "    return local;\n"
		      "}\n"
		      "fun main() -> i64 = {\n"
		      "    var s = same[i64](4);\n"  // s ends at column 9
		      "    return s + withLocal[i64](1);\n"
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_template_ws");
		auto                       uri = openProgram(workspace, under_test, TEMPLATE_PROGRAM);

		// The hints first: the errors they could cause have to show up in the diagnostics.
		assertHints(under_test, uri, WHOLE_FILE, "8:9 : i64\n8:22 x =\n9:30 x =\n");
		under_test.compiler.publishDiagnostics(uri);
		assertTrue(
			under_test.session.noErrors(uri), "Asking for hints must not log errors in templates"
		);
	}

	/**
	 * @brief A `for` loop variable declared without a type gets a hint right after its name,
	 * with `var` and with `let`, and one with a type gets none.
	 */
	void forLoopVariablesTest() {
		constexpr std::string_view FOR_PROGRAM
		    = "fun main() -> i64 = {\n"
		      "    var arr: i64[3] = [1, 2, 3];\n"
		      "    var sum: i64 = 0;\n"
		      "    for (var e in arr) sum = sum + e;\n"  // e ends at column 14
		      "    for (let f in arr) sum = sum + f;\n"  // f ends at column 14
		      "    for (var t: i64 in arr) sum = sum + t;\n"
		      "    return sum;\n"
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_for_ws");
		auto                       uri = openProgram(workspace, under_test, FOR_PROGRAM);

		under_test.compiler.publishDiagnostics(uri);
		assertTrue(under_test.session.noErrors(uri), "FOR_PROGRAM must compile without errors");
		assertHints(under_test, uri, WHOLE_FILE, "3:14 : i64\n4:14 : i64\n");
	}

	/**
	 * @brief Every hint carries the edit that writes it into the code: applying all of them
	 * gives the program with its types written out.
	 */
	void textEditsTest() {
		constexpr std::string_view EDITS_PROGRAM
		    = "fun twice(n: i64) = n * 2;\n"
		      "fun main() -> i64 = {\n"
		      "    var x = twice(1);\n"
		      "    return x;\n"
		      "}\n";
		constexpr std::string_view EDITED_PROGRAM
		    = "fun twice(n: i64) -> i64 = n * 2;\n"
		      "fun main() -> i64 = {\n"
		      "    var x: i64 = twice(n = 1);\n"
		      "    return x;\n"
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_text_edits_ws");
		auto                       uri = openProgram(workspace, under_test, EDITS_PROGRAM);

		const auto result = under_test.compiler.inlayHints(uri, WHOLE_FILE);
		assertTrue(!result.isNull(), "The document is open, so the result must not be null");

		const auto edited = withEdits(EDITS_PROGRAM, result.value());

		assertTrue(
			edited == EDITED_PROGRAM,
			base::strConcat("Expected after the edits:\n", EDITED_PROGRAM, "got:\n", edited)
		);
	}

	/**
	 * @brief A positional argument gets the name of its parameter, in calls of methods and
	 * constructors too. Named arguments, default values, `self` and arguments named like the
	 * parameter get none.
	 */
	void parameterNamesTest() {
		constexpr std::string_view PARAMETERS_PROGRAM
		    = "fun pair(a: i64, b: i64) -> i64 = a + b;\n"                              // 0
		      "fun withDefault(n: i64, m: i64 = 5) -> i64 = n + m;\n"                   // 1
		      "fun show(count: i64) -> i64 = count;\n"                                  // 2
		      "class Counter {\n"                                                       // 3
		      "    count: i64 = 0;\n"                                                   // 4
		      "    fun scale(k: i64) -> i64 = count * k;\n"                             // 5
		      "}\n"                                                                     // 6
		      "fun main() -> i64 = {\n"                                                 // 7
		      "    var b: i64 = 1;\n"                                                   // 8
		      "    var c: Counter = Counter(2);\n"                                      // 9
		      "    var sum: i64 = pair(1, b) + pair(a = 1, b = 2) + withDefault(4);\n"  // 10
		      "    return sum + c.scale(3) + show(c.count);\n"                          // 11
		      "}\n";                                                                    // 12

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_parameters_ws");
		auto                       uri = openProgram(workspace, under_test, PARAMETERS_PROGRAM);

		under_test.compiler.publishDiagnostics(uri);
		assertTrue(
			under_test.session.noErrors(uri), "PARAMETERS_PROGRAM must compile without errors"
		);
		assertHints(
			under_test,
			uri,
			WHOLE_FILE,
			"9:29 count =\n"  // Counter(|2)
			"10:24 a =\n"     // pair(|1, b); `b` is the parameter's name
			"10:65 n =\n"     // withDefault(|4); `m` keeps its default
			"11:25 k =\n"     // c.scale(|3); `show(c.count)` repeats the name
		);
	}

	/**
	 * @brief A double click on a parameter name names that argument and every positional
	 * argument after it.
	 */
	void parameterNameEditsTest() {
		constexpr std::string_view PAIR_PROGRAM
		    = "fun pair(a: i64, b: i64) -> i64 = a + b;\n"
		      "fun main() -> i64 = pair(1, 2);\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_parameter_edits_ws");
		auto                       uri = openProgram(workspace, under_test, PAIR_PROGRAM);

		const auto result = under_test.compiler.inlayHints(uri, WHOLE_FILE);
		assertTrue(!result.isNull() && result.value().size() == 2, "Both arguments must get a hint");

		const auto on_first = withEdits(PAIR_PROGRAM, { result.value().at(0) });
		assertTrue(on_first.ends_with("pair(a = 1, b = 2);\n"), base::strConcat("Got:\n", on_first));
		const auto on_second = withEdits(PAIR_PROGRAM, { result.value().at(1) });
		assertTrue(on_second.ends_with("pair(1, b = 2);\n"), base::strConcat("Got:\n", on_second));
	}

	/**
	 * @brief No hint for the `self` of a method called in an argument, nor for an argument
	 * named like the parameter under a dereference HELIOS adds.
	 */
	void hiddenParameterNamesTest() {
		constexpr std::string_view HIDDEN_PROGRAM
		    = "fun show(count: i64) -> i64 = count;\n"
		      "fun twice(n: i64) -> i64 = n * 2;\n"
		      "class Counter {\n"
		      "    count: i64 = 0;\n"
		      "    fun get() -> i64 = count;\n"
		      "    fun me() -> Counter = Counter(count);\n"
		      "}\n"
		      "fun main() -> i64 = {\n"
		      "    var c: Counter = Counter(1);\n"
		      "    let g = show;\n"
		      "    var v: i64 = 2;\n"
		      "    var n: ref i64 = &v;\n"
		      "    return g(c.get()) + show(c.me().count) + twice(n);\n"  // 12
		      "}\n";

		duck_ls_test::VfsWorkspace workspace("lsp_inlay_hints_hidden_ws");
		auto                       uri = openProgram(workspace, under_test, HIDDEN_PROGRAM);

		under_test.compiler.publishDiagnostics(uri);
		assertTrue(under_test.session.noErrors(uri), "HIDDEN_PROGRAM must compile without errors");

		const auto result = under_test.compiler.inlayHints(uri, WHOLE_FILE);
		assertTrue(!result.isNull(), "The document is open, so the result must not be null");
		for (const auto& hint: result.value()) {
			const auto* label = std::get_if<std::string>(&hint.label);
			assertTrue(label == nullptr || *label != "self =", "A `self` must get no hint");
			assertTrue(hint.position.line != 12, "Line 12 must get no hints");
		}
	}
};

TESTER_COMMON_MAIN("/src/compiler/lsp_interface/tests/");
