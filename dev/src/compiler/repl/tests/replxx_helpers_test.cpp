// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <repl/frontend_implementations/replxx_helpers.hpp>

#include <tester/tester.hpp>

#include <string>
#include <utility>
#include <vector>

using compiler::repl::replxx_helpers::computeBraceIndentDepth;
using compiler::repl::replxx_helpers::extractWordEndingAt;
using compiler::repl::replxx_helpers::mapUtf8CodePoints;
using compiler::repl::replxx_helpers::tokenizeIdentifiers;
using compiler::repl::replxx_helpers::utf8ByteOffset;

class ReplxxHelpersTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS ReplxxHelpersTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(testExtractWordEndingAt);
		TESTER_ADD_TEST(testTokenizeIdentifiers);
		TESTER_ADD_TEST(testComputeBraceIndentDepth);
		TESTER_ADD_TEST(testBlockCommentIndentDepth);
		TESTER_ADD_TEST(testIndentDepthAtCursor);
		TESTER_ADD_TEST(testUtf8ByteOffset);
		TESTER_ADD_TEST(testMapUtf8CodePoints);
	}

private:
	void testExtractWordEndingAt() {
		ASSERT_EQUAL("", extractWordEndingAt("", 0));
		ASSERT_EQUAL("foo", extractWordEndingAt("foo", 3));
		ASSERT_EQUAL("foo_bar", extractWordEndingAt("foo_bar", 7));
		ASSERT_EQUAL("foo", extractWordEndingAt("foo bar", 3));
		ASSERT_EQUAL("", extractWordEndingAt("foo bar", 0));
	}

	void testTokenizeIdentifiers() {
		std::string input  = "foo bar_1 2baz _qux";
		auto        tokens = tokenizeIdentifiers(input);
		ASSERT_EQUAL(4UL, tokens.size());
		ASSERT_EQUAL("foo", tokens[0]);
		ASSERT_EQUAL("bar_1", tokens[1]);
		ASSERT_EQUAL("2baz", tokens[2]);
		ASSERT_EQUAL("_qux", tokens[3]);
	}

	void testComputeBraceIndentDepth() {
		{
			std::string input = "{\n  {\n  }\n";
			ASSERT_EQUAL(1, computeBraceIndentDepth(input, input.size()));
		}
		{
			std::string input = "{ \"{\" }";
			ASSERT_EQUAL(0, computeBraceIndentDepth(input, input.size()));
		}
		{
			std::string input = "{ # {\n }";
			ASSERT_EQUAL(0, computeBraceIndentDepth(input, input.size()));
		}
		{
			std::string input = "{ #{ { } #} }";
			ASSERT_EQUAL(0, computeBraceIndentDepth(input, input.size()));
		}
	}

	void testBlockCommentIndentDepth() {
		const std::vector<std::pair<std::string, u64>> cases = {
			{ "{ #tag{\n } { { #tag} }", 0 },
			{ "{ #tag{\n } #}\n {", 1 },
			{ "{ #tag{\n #other} #TAG} #tagged} }\n", 1 },
			{ "{ #tag{\n '\" # #{\n } #tag} }", 0 },
			{ "{ #tag{ #tag{ #tag} }", 0 },
			{ "{ #outer{ #inner{ #inner} #outer} }", 0 },
			{ "{ #{ #{ #} } #} }", 0 },
			{ "{ #{ #{ #} }", 1 },
			{ "{ #{#{#}#} {", 2 },
			{ "{ #{ #tag{\n #} }", 0 },
			{ "{ #_tag2{\n } #_tag2} }", 0 },
			{ "{ #if{\n } #if} }", 0 },
			{ "{ #zażółć{\n } #zażółć} }", 0 },
			{ "{ #a\u0301{\n #á} }", 1 },
			{ "{ #a\u0301{\n #á} } #a\u0301} }", 0 },
			{ "{ #∂²{\n } #∂²} }", 0 },
			{ "{ #𝛁{\n } #𝛁} }", 0 },
			{ "{ #tag {\n }", 0 },
			{ "{ #1tag{\n }", 0 },
			{ "{ #²tag{\n }", 0 },
			{ "{ #\u0301tag{\n }", 0 },
			{ "{ #tag!{\n }", 0 },
			{ "{ #tag\n }", 0 },
			{ "\"#tag{\" {\n }", 0 },
			{ "# #tag{\n {", 1 },
		};
		for (const auto& [input, expected]: cases)
			assertEqual(expected, computeBraceIndentDepth(input, input.size()), input);
	}

	void testIndentDepthAtCursor() {
		const std::string input   = "{ #ą{\n } #ą} }";
		const auto        closing = input.find("#ą}");
		ASSERT_EQUAL(1, computeBraceIndentDepth(input, closing + 2));
		ASSERT_EQUAL(1, computeBraceIndentDepth(input, closing + std::string("#ą}").size()));
		ASSERT_EQUAL(0, computeBraceIndentDepth(input, input.size() + 10));
		ASSERT_EQUAL(1, computeBraceIndentDepth(input, std::string("{ #").size() + 1));
		ASSERT_EQUAL(0, computeBraceIndentDepth(input, 0));
	}

	void testUtf8ByteOffset() {
		const std::string input = "aą∂𝛁z";
		ASSERT_EQUAL(0, utf8ByteOffset(input, 0));
		ASSERT_EQUAL(1, utf8ByteOffset(input, 1));
		ASSERT_EQUAL(3, utf8ByteOffset(input, 2));
		ASSERT_EQUAL(6, utf8ByteOffset(input, 3));
		ASSERT_EQUAL(10, utf8ByteOffset(input, 4));
		ASSERT_EQUAL(input.size(), utf8ByteOffset(input, 5));
		ASSERT_EQUAL(input.size(), utf8ByteOffset(input, 10));
		ASSERT_EQUAL(0, utf8ByteOffset("", 10));
	}

	void testMapUtf8CodePoints() {
		ASSERT_EQUAL("abc", mapUtf8CodePoints("abc"));

		{
			std::string input = std::string(
				"a\xC3"
				"\xA9"
				"b"
			);
			auto mapped = mapUtf8CodePoints(input, '*');
			ASSERT_EQUAL("a*b", mapped);
			ASSERT_EQUAL(3UL, mapped.size());
		}
		{
			std::string input  = std::string("\xF0\x9F\x98\x80");
			auto        mapped = mapUtf8CodePoints(input, '_');
			ASSERT_EQUAL("_", mapped);
			ASSERT_EQUAL(1UL, mapped.size());
		}
	}

public:
	~ReplxxHelpersTest() override = default;
};

TESTER_COMMON_MAIN("/src/compiler/repl/tests/");
