// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/config/build_type.hpp>
#include <base/except/exceptions.hpp>

#include <filesystem/file.hpp>
#include <lexer/token.hpp>
#include <tester/tester.hpp>
#include <token_source/source.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

class SimpleLexerTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS SimpleLexerTest

	MBox<tokenizer::TokenSource> td;

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(testBasicStructure);
		TESTER_ADD_TEST(testGroup0);
		TESTER_ADD_TEST(testGroup1);
		TESTER_ADD_TEST(testGroup2);
		TESTER_ADD_TEST(testGroup3);
		TESTER_ADD_TEST(testGroup4);
		TESTER_ADD_TEST(testGroup5);
		TESTER_ADD_TEST(testGroup6);
		TESTER_ADD_TEST(testGroup7);
		TESTER_ADD_TEST(testGroup8);
		TESTER_ADD_TEST(testGroup9);
		TESTER_ADD_TEST(testSourcePosition);
		TESTER_ADD_TEST(testLiteralTextIsNotKeyword);
		TESTER_ADD_TEST(testDescribeSentinelsDoNotLeakInternalNames);
		TESTER_ADD_TEST(testNumberFollowedByRange);
		TESTER_ADD_TEST(testNamedBlockComments);
		TESTER_ADD_TEST(testNestedBlockComments);
		TESTER_ADD_TEST(testRetainedCommentKinds);
	}

	~SimpleLexerTest() override = default;

protected:
	void beforeAll() override {
		lang_def::setKeywordMode(lang_def::KeywordMode::DucklingSource);

		fs::File file(path("token_code.duck"));
		td = tokenizer::makeTokenSource(file);
		td->tokenize();
	}

private:
	constexpr static std::array<std::string_view, 10> GROUP_NAMES
	    = { "",        "keyword",    "operator", "identifier", "special",
	        "comment", "numLiteral", "string",   "char",       "formatstring" };

	void testBasicStructure() {
		assertTrue(td->getTokenData().tokens.size() == 10, "Wrong amount of top-level token groups");
	}

	void checkTokenIsBracketGroup(usize index) {
		assertTrue(
			td->getTokenData().tokens[index].isBracketGroup(), "Token is not a bracket group"
		);
	}

	void testGroup0() {
		checkTokenIsBracketGroup(0);
		const auto& inner_tokens = td->getTokenData().tokens[0].getRecursive();

		assertTrue(
			inner_tokens.size() == 3, "Expected 3 tokens, got " + std::to_string(inner_tokens.size())
		);

		assertTrue(
			inner_tokens[0].isBracketGroup(lexer::Token::BracketType::Round),
			"First token is not a round bracket group"
		);

		assertTrue(
			inner_tokens[1].isBracketGroup(lexer::Token::BracketType::Square),
			"Second token is not a square bracket group"
		);

		assertTrue(
			inner_tokens[2].isBracketGroup(lexer::Token::BracketType::Curly),
			"Third token is not a curly bracket group"
		);

		for (usize i = 0; i < 3; i++) {
			assertTrue(
				inner_tokens[i].getRecursive().empty(),
				"Group " + std::to_string(i) + " is not empty"
			);
		}
	}

	template<usize index, lexer::Token::Type token_type, bool (lexer::Token::*isTokenType)() const>
	void testTokenGroup() {
		checkTokenIsBracketGroup(index);
		auto& inner_tokens = td->getTokenData().tokens[index].getRecursive();
		message("got " + std::to_string(inner_tokens.size()) + " tokens");
		for (const auto& token: inner_tokens) {
			assertTrue(
				token.getType() == token_type,
				std::string("Type of token `") + std::string(token.getStrValue()) + "` is not a "
			        + std::string(GROUP_NAMES[index]),
				false
			);
			assertTrue(
				(token.*isTokenType)(),
				std::string("Token `") + std::string(token.getStrValue()) + "` is not a "
			        + std::string(GROUP_NAMES[index]),
				false
			);
		}
	}

	void testGroup1() {
		testTokenGroup<1, lexer::Token::Type::Keyword, &lexer::Token::isKeyword>();
	}

	void testGroup2() {
		testTokenGroup<2, lexer::Token::Type::Identifier, &lexer::Token::isIdentifier>();
	}

	void testGroup3() {
		testTokenGroup<3, lexer::Token::Type::Operator, &lexer::Token::isOperatorSymbol>();
	}

	void testGroup4() {
		testTokenGroup<4, lexer::Token::Type::Special, &lexer::Token::isSpecial>();
	}

	void testGroup5() {
		testTokenGroup<5, lexer::Token::Type::Comment, &lexer::Token::isComment>();
	}

	void testGroup6() {
		testTokenGroup<6, lexer::Token::Type::NumLiteralGroup, &lexer::Token::isNumLiteralGroup>();
	}

	void testGroup7() { testTokenGroup<7, lexer::Token::Type::String, &lexer::Token::isString>(); }

	void testGroup8() { testTokenGroup<8, lexer::Token::Type::Char, &lexer::Token::isChar>(); }

	void testGroup9() {
		testTokenGroup<9, lexer::Token::Type::FormatString, &lexer::Token::isFormatString>();
	}

	/**
	 * @brief A string or char whose text is a keyword or a special (`"match"`, `';'`) must not be
	 * recognised as one, or the parser reads `return "match";` as a `match` expression.
	 */
	void testLiteralTextIsNotKeyword() {
		for (usize group: { 7UZ, 8UZ }) {
			for (const auto& token: td->getTokenData().tokens[group].getRecursive()) {
				assertTrue(
					not token.is(lang_def::Keyword::Match) and not token.is(lang_def::Keyword::If)
				        and not token.is(lang_def::Special::Semicolon),
					base::strConcat(
						"Literal `", token.getStrValue(), "` is read as a keyword/special"
					)
				);
			}
		}

		const auto& keywords = td->getTokenData().tokens[1].getRecursive();
		ASSERT_TRUE(keywords.at(3).is(lang_def::Keyword::If));
		ASSERT_TRUE(
			td->getTokenData().tokens[4].getRecursive().at(0).is(lang_def::Special::Semicolon)
		);
	}

	/**
	 * @brief `Token::describe()` is what parser diagnostics print after `but got: `. A sentinel
	 * should not be printed as such, but as a boundary description.
	 */
	void testDescribeSentinelsDoNotLeakInternalNames() {
		const auto pos = dia::SourcePosition::fakePosition();

		const auto check = [&](std::string_view what, const lexer::Token& token) {
			const std::string described = token.describe();

			assertTrue(
				described.find("Sentinel") == std::string::npos,
				base::strConcat(what, ": `", described, "` leaks the internal token kind")
			);
			assertTrue(
				described.find("''") == std::string::npos,
				base::strConcat(what, ": `", described, "` contains an empty quoted payload")
			);
			assertTrue(
				not described.empty(), base::strConcat(what, ": rendered an empty description")
			);
		};

		check("end of the fallback window", lexer::Token::makeIdentifier("x", pos).asSentinel());
		check("end of file", lexer::Token::makeSentinelEof(pos));
		check("beginning of file", lexer::Token::makeSentinelBof(pos));

		for (const char* bracket: { "(", ")", "[", "]", "{", "}" })
			check(
				base::strConcat("bracket `", bracket, "`"),
				lexer::Token::makeSentinel(base::RawView(bracket), pos)
			);
	}

	/**
	 * @brief Lexes `code` and checks that its top-level tokens are exactly `expected`, as text.
	 */
	void checkTokenTexts(std::string_view code, std::initializer_list<std::string_view> expected) {
		auto source = tokenizer::makeTokenSource(
			fs::FileManager::createRandomVirtualFile(std::string(code))
		);
		ASSERT_TRUE(source->tokenize());

		std::vector<std::string_view> got;
		for (const auto& token: source->getTokenData().tokens) got.push_back(token.getStrValue());

		std::string got_joined;
		for (auto text: got) got_joined += base::strConcat("`", text, "` ");
		assertTrue(
			std::ranges::equal(got, expected),
			base::strConcat("Unexpected tokens for `", code, "`: ", got_joined)
		);
	}

	/**
	 * @brief A number directly followed by `..` is an integer and a range operator, not the
	 * float `1.` followed by a lone `.`; a single trailing dot still makes a float.
	 */
	void testNumberFollowedByRange() {
		checkTokenTexts("1..2", { "1", "..", "2" });
		checkTokenTexts("1 .. 2", { "1", "..", "2" });
		checkTokenTexts("0..10", { "0", "..", "10" });
		checkTokenTexts("1..", { "1", ".." });
		checkTokenTexts("1.5..2.5", { "1.5", "..", "2.5" });
		checkTokenTexts("1e3..2", { "1e3", "..", "2" });
		checkTokenTexts("1u32..2u32", { "1u32", "..", "2u32" });
		checkTokenTexts("1...2", { "1", "...", "2" });

		checkTokenTexts("1.", { "1." });
		checkTokenTexts("1.+2", { "1", ".+", "2" });
		checkTokenTexts("5.*100.", { "5", ".*", "100." });
		checkTokenTexts("1. .2", { "1.", ".2" });

		auto source = tokenizer::makeTokenSource(fs::FileManager::createRandomVirtualFile("1..2"));
		ASSERT_TRUE(source->tokenize());
		const auto& tokens = source->getTokenData().tokens;
		ASSERT_TRUE(tokens.at(0).isNumLiteralGroup());
		ASSERT_TRUE(tokens.at(1).isOperatorSymbol());
		ASSERT_TRUE(tokens.at(1).asNamedOperator() == lang_def::NamedOperator::Range);
		ASSERT_TRUE(tokens.at(2).isNumLiteralGroup());
	}

	void testNamedBlockComments() {
		checkTokenTexts("1 #tag{\ncomment #} still comment\n#tag}2", { "1", "2" });
		checkTokenTexts("#tag{#other} #Tag} #ta} #tagged} #tag}after", { "after" });
		checkTokenTexts("#tag{#{ #inner{body #inner} #} #tag}after", { "after" });
		checkTokenTexts("#tag{#tag{body #tag}after", { "after" });
		checkTokenTexts("#tag{#tag}after", { "after" });
		checkTokenTexts("#_tag2{#_tag2}after", { "after" });
		checkTokenTexts("#zażółć{#ZAŻÓŁĆ} #zażółć}after", { "after" });
		checkTokenTexts("#a\u0301{#á} #a\u0301}after", { "after" });
		checkTokenTexts("#{comment#}after", { "after" });
		checkTokenTexts("#tag text\nafter", { "after" });
		checkTokenTexts("#tag { #tag}\nafter", { "after" });
		checkTokenTexts("#1tag{\nafter", { "after" });
		checkTokenTexts("#tag-{\nafter", { "after" });
		checkTokenTexts("#tag", {});
		checkTokenTexts("#", {});
	}

	/** @brief Unnamed block comments nest, named ones end at the first matching delimiter. */
	void testNestedBlockComments() {
		checkTokenTexts("1 #{ a\n#{ b #}\nc #}2", { "1", "2" });
		checkTokenTexts("#{#{#}#}after", { "after" });
		checkTokenTexts("#{ #{ #{ #} #} #{ #} #}after", { "after" });
		checkTokenTexts("#{ # #{ #} #}after", { "after" });
		checkTokenTexts("#{ ##{ ##} #}after", { "after" });
		checkTokenTexts("#{ { #}after", { "after" });
		checkTokenTexts("#{ #tag{ #}after", { "after" });
		checkTokenTexts("#tag{ #{ #tag}after", { "after" });
		checkTokenTexts("#{ a #} b #{ c #}", { "b" });
	}

	void testRetainedCommentKinds() {
		using Token                    = lexer::Token;
		const std::string_view comment = "#tag{#} #other} #tag}";
		auto                   source  = tokenizer::makeTokenSource(
			fs::FileManager::createRandomVirtualFile(
				base::strConcat("#line\n", comment, "after\n#{block #{nested#} #}")
			)
		);
		ASSERT_TRUE(source->tokenize({ .keep_comments = true }));
		const auto& tokens = source->getTokenData().tokens;
		ASSERT_EQUAL(tokens.size(), 4);
		ASSERT_TRUE(tokens.at(0).getCommentKind() == Token::CommentKind::Line);
		ASSERT_TRUE(tokens.at(1).isComment());
		ASSERT_TRUE(tokens.at(1).getCommentKind() == Token::CommentKind::Block);
		ASSERT_EQUAL(tokens.at(1).getStrValue(), comment);
		ASSERT_EQUAL(tokens.at(1).getPosition().getStart(), 6);
		ASSERT_EQUAL(tokens.at(1).getPosition().getEnd(), 6 + comment.size() - 1);
		ASSERT_EQUAL(tokens.at(2).getStrValue(), "after");
		ASSERT_EQUAL(tokens.at(2).getPosition().getStart(), 6 + comment.size());
		if constexpr (base::IS_BUILD_TYPE_DEV) {
			assertThrows<base::Panic>(
				[&] { std::ignore = tokens.at(2).getCommentKind(); },
				"getCommentKind accepted an identifier"
			);
		}
		ASSERT_TRUE(tokens.at(3).getCommentKind() == Token::CommentKind::Block);
		ASSERT_EQUAL(tokens.at(3).getStrValue(), "#{block #{nested#} #}");
	}

	void testSourcePosition() {
		const auto& position = td->getTokenData().tokens[1].getRecursive().front().getPosition();
		auto [line, column]  = position.getStartLineColumn();
		ASSERT_EQUAL(line, 5);
		ASSERT_EQUAL(column, 2);
		ASSERT_EQUAL(position.getStart(), 15);
		ASSERT_EQUAL(position.getEnd(), 19);
	}
};

TESTER_COMMON_MAIN("/src/common/tokenizer/lexer/tests/");
