// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <diagnostic/core/diagnostic_arguments.hpp>
#include <filesystem/file.hpp>
#include <tester/tester.hpp>
#include <token_source/source.hpp>

#include <array>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class LexerErrorTests: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS LexerErrorTests

	struct GenExample;
	static std::vector<GenExample*> examples;

	struct GenExample {
		std::string code;

		GenExample(std::string code): code(std::move(code)) { examples.push_back(this); }

		virtual bool operator()() = 0;
		[[nodiscard]]
		virtual std::string message() const
			= 0;

		virtual ~GenExample() = default;
	};

	template<bool good = true>
	struct Example: public GenExample {
		Example(std::string code): GenExample(std::move(code)) {}

		bool operator()() override {
			auto file = tokenizer::makeTokenSource(fs::FileManager::createRandomVirtualFile(code));
			return file->tokenize() == good;
		}

		[[nodiscard]]
		std::string message() const override {
			std::stringstream ss;
			ss << "Unexpected behaviour while lexing: `" << code << "`";
			ss << " expected parsing to " << (good ? "succeed" : "fail") << ".";
			return ss.str();
		}
	};

	template<bool good>
	void testExample(Example<good>& example) {
		assertTrue(example(), example.message());
	}

	std::array<std::unique_ptr<GenExample>, 6> unclosed_eof = {
		std::make_unique<Example<false>>("("), std::make_unique<Example<false>>("{"),
		std::make_unique<Example<false>>("["), std::make_unique<Example<false>>("\""),
		std::make_unique<Example<false>>("'"), std::make_unique<Example<false>>("#{"),
	};

	std::array<std::unique_ptr<GenExample>, 2> unclosed_eol = {
		std::make_unique<Example<false>>("\"\n"),
		std::make_unique<Example<false>>("'\n"),
	};

	// Literals ending in a backslash right before EOF must produce an
	// unclosed-literal diagnostic instead of crashing the lexer.
	std::array<std::unique_ptr<GenExample>, 3> trailing_backslash_eof = {
		std::make_unique<Example<false>>(R"("abc\)"),
		std::make_unique<Example<false>>(R"('a\)"),
		std::make_unique<Example<false>>(R"(f"abc\)"),
	};

	std::array<std::unique_ptr<GenExample>, 2> bad_char_count = {
		std::make_unique<Example<false>>("''"),
		std::make_unique<Example<false>>("'aaaa'"),
	};

	std::array<std::unique_ptr<GenExample>, 4> good_char = {
		std::make_unique<Example<true>>("'a'"),
		std::make_unique<Example<true>>("'z'"),
		std::make_unique<Example<true>>("'+'"),
		std::make_unique<Example<true>>("'\\n'"),
	};

	std::array<std::unique_ptr<GenExample>, 4> bad_fmt_str = {
		std::make_unique<Example<false>>(R"(f")"),
		std::make_unique<Example<false>>(R"(f"\n)"),
		std::make_unique<Example<false>>(R"(f"{")"),
		std::make_unique<Example<false>>(R"(f"{}x)"),
	};

	std::array<std::unique_ptr<GenExample>, 1> bad_type_specifier
		= { std::make_unique<Example<false>>("123abc") };

	Example<false> bad_char_start{ "\xCC\x80" };

	void exampleTests() {
		for (auto e: examples) assertTrue((*e)(), e->message());
	}

	void checkMessageLocation(
		const dia::dia_args::Message& message, u64 line, u64 column, u64 end_column
	) {
		const auto& component = dynamic_cast<const dia::dia_args::CodeLocationComponent&>(
			*message.arguments.at("code_location")
		);
		const auto& location = component.location;
		ASSERT_EQUAL(line, location.line);
		ASSERT_EQUAL(column, location.column);
		ASSERT_EQUAL(line, location.end_line.value());
		ASSERT_EQUAL(end_column, location.end_column.value());
	}

	void checkMultilineStringError(
		std::string_view tail,
		std::string_view expected_name,
		std::string_view expected_text,
		u64              line,
		u64              column,
		u64              end_column
	) {
		// Place the opening quotes at line 2, columns 3–5, so a misplaced diagnostic is visible.
		auto source = tokenizer::makeTokenSource(fs::FileManager::createRandomVirtualFile(
			std::string("# comment\n  \"\"\"").append(tail)
		));
		ASSERT_TRUE(!source->tokenize());

		std::vector<CRef<dia::dia_args::Diagnostic>> diagnostics;
		source->getIntLogger()->collectDiagnostics(diagnostics);
		ASSERT_EQUAL(diagnostics.size(), 1);
		const auto& message = diagnostics.front()->main_message;
		ASSERT_EQUAL(message.metadata.name, expected_name);
		checkMessageLocation(message, line, column, end_column);

		std::ostringstream rendered;
		dia::Logger::evaluateToTerminalMessage(diagnostics.front(), rendered, false);
		ASSERT_TRUE(rendered.str().find(expected_text) != std::string::npos);
	}

	void testUnclosedMultilineStrings() {
		const std::array<std::string_view, 8> tails = {
			"", "\nfirst\nsecond", "\n\"", "\n\"\"", "\n\\", "\n\\\"", "\n\\\"\"\"", "\r\nline\r\n",
		};
		for (const auto tail: tails) {
			checkMultilineStringError(
				tail, "unclosed_multiline_string_eof_error", "Unterminated multiline string.", 2, 3, 5
			);
		}
	}

	void testMultilineStringMissingEOL() {
		// Include both delimiters so a missing line break cannot be mistaken for EOF.
		const std::array<std::string_view, 4> begin_tails = {
			R"(""")",
			"first\n\"\"\"",
			" \n\"\"\"",
			"\t\r\n\"\"\"",
		};
		for (const auto tail: begin_tails) {
			checkMultilineStringError(
				tail,
				"missing_eol_after_multiline_string_opening",
				R"(Expected a line break immediately after the opening """.)",
				2,
				6,
				6
			);
		}

		const std::array<std::string_view, 2> end_tails = {
			"\nfirst\"\"\"",
			"\r\nabc  \"\"\"",
		};
		for (const auto tail: end_tails) {
			checkMultilineStringError(
				tail,
				"missing_eol_before_multiline_string_closing",
				R"(The closing """ must be on a separate line from the string content.)",
				3,
				6,
				8
			);
		}
	}

	void testInsufficientMultilineStringIndent() {
		constexpr std::string_view EXPECTED_TEXT = "Insufficient indentation in multiline string.";
		constexpr std::string_view EXPECTED_NAME = "insufficient_multiline_string_indent";
		// Point to the first character of the text where indentation was still required.
		checkMultilineStringError("\n a\n  \"\"\"", EXPECTED_NAME, EXPECTED_TEXT, 3, 2, 2);
		checkMultilineStringError("\n  a\n b\n  \"\"\"", EXPECTED_NAME, EXPECTED_TEXT, 4, 2, 2);
	}

	void testMultilineStringIndentMismatch() {
		checkMultilineStringError(
			"\n \ta\n  \"\"\"",
			"multiline_string_indent_mismatch",
			"Unexpected tab in multiline string indentation. Expected a space.",
			3,
			2,
			2
		);
		checkMultilineStringError(
			"\n  a\n \t\"\"\"",
			"multiline_string_indent_mismatch",
			"Unexpected space in multiline string indentation. Expected a tab.",
			3,
			2,
			2
		);
	}

	void testMultilineStringIndentNote() {
		constexpr std::string_view EXPECTED_NOTE
			= "The closing delimiter defines the required indentation prefix.";

		// Both lines have invalid indentation. Only the first error should be reported.
		const std::array<std::pair<std::string_view, std::string_view>, 2> cases = { {
			{ "\"\"\"\n  first\n\tsecond\n    \"\"\"", "insufficient_multiline_string_indent" },
			{ "\"\"\"\r\n   first\r\n second\r\n  \t \"\"\"", "multiline_string_indent_mismatch" },
		} };
		for (const auto& [code, expected_error]: cases) {
			auto source
				= tokenizer::makeTokenSource(fs::FileManager::createRandomVirtualFile(code));
			ASSERT_TRUE(!source->tokenize());

			std::vector<CRef<dia::dia_args::Diagnostic>> diagnostics;
			source->getIntLogger()->collectDiagnostics(diagnostics);
			ASSERT_EQUAL(1, diagnostics.size());
			const auto& diagnostic = *diagnostics.front();
			const auto& error      = diagnostic.main_message;
			ASSERT_EQUAL(expected_error, error.metadata.name);
			checkMessageLocation(error, 2, 3, 3);

			// The note spans the entire indentation prefix, excluding the closing quotes.
			ASSERT_EQUAL(1, error.attached_messages.size());
			const auto& note = diagnostic.linked_messages.at(error.attached_messages.front());
			ASSERT_EQUAL("note", note.metadata.type);
			ASSERT_EQUAL("multiline_string_indent_note", note.metadata.name);
			checkMessageLocation(note, 4, 1, 4);

			std::ostringstream rendered;
			dia::Logger::evaluateToTerminalMessage(diagnostics.front(), rendered, false);
			ASSERT_TRUE(rendered.str().find(EXPECTED_NOTE) != std::string::npos);
		}
	}

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(exampleTests);
		TESTER_ADD_TEST(testUnclosedMultilineStrings);
		TESTER_ADD_TEST(testMultilineStringMissingEOL);
		TESTER_ADD_TEST(testInsufficientMultilineStringIndent);
		TESTER_ADD_TEST(testMultilineStringIndentMismatch);
		TESTER_ADD_TEST(testMultilineStringIndentNote);
	}

public:
	~LexerErrorTests() override = default;
};

std::vector<LexerErrorTests::GenExample*> LexerErrorTests::examples = {};

TESTER_COMMON_MAIN("/src/compiler/tokenizer/lexer/tests");
