// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "test_utils.hpp"

#include <frontend/module_tree/module_flags/module_flags.hpp>
#include <global_state/global_logger.hpp>
#include <lsp_interface/compiler.hpp>
#include <lsp_interface/files_cache.hpp>
#include <lsp_interface/semantic_tokens.hpp>
#include <lsp_interface/server_session.hpp>

#include <diagnostic/logger.hpp>
#include <query_framework/module_flags/module_flags.hpp>
#include <tester/tester.hpp>

#include <cctype>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace {
	using TokenType = lsp::SemanticTokenTypes;

	/**
	 * @brief A compiler over the singleton VFS, wired to a session that collects what it is
	 * asked to push.
	 *
	 * One is shared by the whole suite. The query context, the loaded packages and the VFS are
	 * global anyway, so diagnostics of earlier tests reach later ones; a compiler per test would
	 * give each a files cache that cannot name the cache twins of the documents earlier tests
	 * opened. Every test uses its own workspace instead.
	 */
	struct CompilerUnderTest final {
		CompilerUnderTest():
			  files(duck_ls_test::VfsWorkspace::vfs()),
			  compiler{ &session, &files } {}

		duck_ls_test::StringStream      stream{ "" };
		lsp::ServerEndpoint             endpoint{ stream };
		duck_ls_test::CollectingSession session{ base::Ref<lsp::ServerEndpoint>(&endpoint) };
		duck_ls::FilesCache             files;
		duck_ls::Compiler               compiler;
	};

	/**
	 * @brief One token with its position made absolute again, and the text it covers.
	 */
	struct DecodedToken final {
		lsp::Uint   line      = 0;
		lsp::Uint   character = 0;
		lsp::Uint   length    = 0;
		TokenType   type      = TokenType::MAX_VALUE;
		lsp::Uint   modifiers = 0;
		std::string text{};
		/// False when the token reaches past the end of its line, or past the last line.
		bool in_range = true;
	};

	using AnswerKind = duck_ls::SemanticTokensAnswer::Kind;

	std::string_view kindName(AnswerKind kind) {
		switch (kind) {
		case AnswerKind::Tokens:
			return "tokens";
		case AnswerKind::NoDocument:
			return "no document";
		case AnswerKind::KeepPrevious:
			return "keep previous";
		}
		return "<invalid>";
	}

	using TokenModifier = lsp::SemanticTokenModifiers;

	/**
	 * @brief The modifiers set in `bits`, as `[declaration,readonly]`, or nothing when none is.
	 */
	std::string modifierNames(lsp::Uint bits) {
		std::string names;
		for (usize i = 0; i < 32; i++) {
			if ((bits & (lsp::Uint{ 1 } << i)) == 0) continue;
			if (!names.empty()) names += ',';
			names += i < static_cast<usize>(TokenModifier::MAX_VALUE)
			           ? std::string(
							 lsp::SemanticTokenModifiersEnum(static_cast<TokenModifier>(i)).value()
						 )
			           : "<invalid bit " + std::to_string(i) + ">";
		}
		return names.empty() ? names : "[" + names + "]";
	}

	std::string typeName(TokenType type) {
		if (type >= TokenType::MAX_VALUE)
			return "<invalid " + std::to_string(static_cast<usize>(type)) + ">";
		return std::string(lsp::SemanticTokenTypesEnum(type).value());
	}

	/**
	 * @brief The text of a diagnostic message, which the protocol allows to be plain or markup.
	 */
	template<typename T>
	std::string textOf(const T& message) {
		if constexpr (std::is_convertible_v<const T&, std::string_view>)
			return std::string(std::string_view(message));
		else if constexpr (requires { message.value; })
			return textOf(message.value);
		else
			return std::visit([](const auto& alternative) { return textOf(alternative); }, message);
	}

	/**
	 * @brief Splits a UTF-8 line into code points.
	 *
	 * Columns count UTF-16 units by default, which is one per code point for everything outside
	 * the astral planes. The test sources stay inside the Basic Multilingual Plane, so code
	 * points are the correct oracle, and a byte-based server would be caught.
	 */
	std::vector<std::string> codePoints(std::string_view line) {
		std::vector<std::string> result;
		for (usize i = 0; i < line.size();) {
			const auto lead  = static_cast<unsigned char>(line.at(i));
			usize      width = lead < 0x80           ? 1
			                 : (lead >> 5) == 0b110  ? 2
			                 : (lead >> 4) == 0b1110 ? 3
			                                         : 4;
			width            = std::min(width, line.size() - i);
			result.emplace_back(line.substr(i, width));
			i += width;
		}
		return result;
	}

	std::vector<std::vector<std::string>> splitLines(std::string_view source) {
		std::vector<std::vector<std::string>> lines;
		usize                                 begin = 0;
		while (true) {
			const auto end = source.find('\n', begin);
			lines.push_back(codePoints(source.substr(begin, end - begin)));
			if (end == std::string_view::npos) break;
			begin = end + 1;
		}
		return lines;
	}

	/**
	 * @brief Undoes the relative encoding of `tokens`, reading the covered text from `source`.
	 *
	 * Never throws: a token outside of its line is kept with `in_range` false, so the invariant
	 * check can report it with the rest of the file.
	 */
	std::vector<DecodedToken> decode(const lsp::SemanticTokens& tokens, std::string_view source) {
		const auto lines = splitLines(source);

		std::vector<DecodedToken> result;
		lsp::Uint                 line      = 0;
		lsp::Uint                 character = 0;
		for (usize i = 0; i + 5 <= tokens.data.size(); i += 5) {
			const auto delta_line = tokens.data.at(i);
			line += delta_line;
			character = delta_line == 0 ? character + tokens.data.at(i + 1) : tokens.data.at(i + 1);

			DecodedToken token{
				.line      = line,
				.character = character,
				.length    = tokens.data.at(i + 2),
				.type      = static_cast<TokenType>(tokens.data.at(i + 3)),
				.modifiers = tokens.data.at(i + 4),
			};
			token.in_range
			    = line < lines.size() && character + token.length <= lines.at(line).size();
			if (token.in_range)
				for (lsp::Uint k = 0; k < token.length; k++)
					token.text += lines.at(line).at(character + k);
			result.push_back(std::move(token));
		}
		return result;
	}

	std::string render(const std::vector<DecodedToken>& tokens) {
		std::string rendered;
		for (const auto& token: tokens)
			rendered += std::to_string(token.line) + ":" + std::to_string(token.character) + "["
			          + (token.in_range ? token.text : "<out of range>") + ":"
			          + typeName(token.type) + modifierNames(token.modifiers) + "] ";
		return rendered;
	}

	/**
	 * @brief Whether `text` is spelled like a name: no keyword, literal or punctuation is.
	 */
	bool looksLikeName(std::string_view text) {
		if (text.empty()) return false;
		const auto first = static_cast<unsigned char>(text.front());
		return first == '_' || std::isalpha(first) != 0 || first >= 0x80;
	}

	/**
	 * @brief The names of `line` as `text:type text:type ...`, in source order.
	 */
	std::string renderNames(const std::vector<DecodedToken>& tokens, lsp::Uint line) {
		std::string rendered;
		for (const auto& token: tokens) {
			if (token.line != line) continue;
			if (!rendered.empty()) rendered += ' ';
			rendered += token.text + ":" + typeName(token.type) + modifierNames(token.modifiers);
		}
		return rendered;
	}

	std::optional<TokenType> typeAt(
		const std::vector<DecodedToken>& tokens, lsp::Uint line, std::string_view text
	) {
		for (const auto& token: tokens)
			if (token.line == line && token.text == text) return token.type;
		return std::nullopt;
	}

	/**
	 * @brief An opened package. The VFS keeps its files after `workspace` goes away, so a copy is
	 * only needed to name more of its files.
	 */
	struct Opened final {
		duck_ls_test::VfsWorkspace workspace;
		lsp::Uri                   main_uri;
	};
}

class LspSemanticTokensTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS LspSemanticTokensTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(legendTest);
		TESTER_ADD_TEST(onlyNamesAreReportedTest);
		TESTER_ADD_TEST(functionsAndParametersTest);
		TESTER_ADD_TEST(namesResolveByScopeTest);
		TESTER_ADD_TEST(namespaceTest);
		TESTER_ADD_TEST(classMembersTest);
		TESTER_ADD_TEST(constTypeAndValueTest);
		TESTER_ADD_TEST(importedModuleTest);
		TESTER_ADD_TEST(assignmentTest);
		TESTER_ADD_TEST(namedArgumentsTest);
		TESTER_ADD_TEST(classAsTypeIsNotANamespaceTest);
		TESTER_ADD_TEST(matchIsNotANamespaceTest);
		TESTER_ADD_TEST(castIsNotANamespaceTest);
		TESTER_ADD_TEST(defaultArgumentStaysInDeclarationTest);
		TESTER_ADD_TEST(typeErrorDegradesOnlyItsExpressionTest);
		TESTER_ADD_TEST(failedExpressionIsNotSplitTest);
		TESTER_ADD_TEST(brokenPackageReportsNothingTest);
		TESTER_ADD_TEST(wireFormatTest);
		TESTER_ADD_TEST(columnsCountCodePointsTest);
		TESTER_ADD_TEST(followsWholeDocumentEditsTest);
		TESTER_ADD_TEST(followsRangeEditsTest);
		TESTER_ADD_TEST(recoversWhenPackageParsesAgainTest);
		TESTER_ADD_TEST(keepsPreviousOnlyAfterAnAnalysisTest);
		TESTER_ADD_TEST(brokenOtherFileKeepsPreviousTest);
		TESTER_ADD_TEST(followsEditsInAnotherFileTest);
		TESTER_ADD_TEST(unknownDocumentTest);
	}

protected:
	void beforeAll() override {
		global_state::setters::setGlobalLogger(makeBox<dia::Logger>());
		query::setTrackReverseGraph(true);
		compiler::frontend::use_module_modifier_remove = true;
	}

private:
	CompilerUnderTest under_test;

	/**
	 * @brief A workspace name no other test in this process uses: the VFS is a singleton and
	 * never forgets a file.
	 */
	static std::string uniqueName(std::string_view label) {
		static usize next = 0;
		return "lsp_sem_" + std::to_string(next++) + "_" + std::string(label);
	}

	Opened openPackage(
		CompilerUnderTest&                                                   c,
		std::string_view                                                     label,
		std::string_view                                                     main_content,
		std::initializer_list<std::pair<std::string_view, std::string_view>> others = {}
	) {
		duck_ls_test::VfsWorkspace workspace(uniqueName(label));
		workspace.add("pkg/pkg.dk", main_content);
		for (const auto& [path, content]: others) workspace.add(path, content);
		auto main_uri = workspace.uriOf("pkg/pkg.dk");

		c.compiler.addWorkspace(workspace.uriOf());
		c.compiler.openDocument(main_uri, "duckling", 1, main_content);
		return { .workspace = workspace, .main_uri = main_uri };
	}

	/**
	 * @brief Requests the tokens of `uri`, checks the encoding invariants every response must
	 * hold, and decodes them against `content`.
	 */
	std::vector<DecodedToken> tokensOf(
		CompilerUnderTest& c, const lsp::Uri& uri, std::string_view content
	) {
		auto answer = c.compiler.semanticTokens(uri);
		assertTrue(
			answer.kind == AnswerKind::Tokens,
			"An opened document must have semantic tokens, was: "
		        + std::string(kindName(answer.kind))
		);
		const auto& raw = answer.tokens;

		assertTrue(raw.data.size() % 5 == 0, "The data must be made of groups of five");
		const auto known_modifiers
		    = (lsp::Uint{ 1 } << static_cast<lsp::Uint>(TokenModifier::MAX_VALUE)) - 1;
		for (usize i = 4; i < raw.data.size(); i += 5)
			assertTrue(
				(raw.data.at(i) & ~known_modifiers) == 0, "Only modifiers in the legend may be set"
			);

		auto tokens = decode(raw, content);
		for (usize i = 0; i < tokens.size(); i++) {
			const auto& token = tokens.at(i);
			assertTrue(
				token.in_range && looksLikeName(token.text),
				"Only names may be reported: " + render(tokens)
			);
			assertTrue(token.length > 0, "A token must not be empty: " + render(tokens));
			assertTrue(token.in_range, "A token must end on its own line: " + render(tokens));
			assertTrue(
				token.type < TokenType::MAX_VALUE,
				"A token must have a legend type: " + render(tokens)
			);
			if (i == 0) continue;
			const auto& previous = tokens.at(i - 1);
			assertTrue(
				previous.line < token.line
			        || (previous.line == token.line
			            && previous.character + previous.length <= token.character),
				"Tokens must be sorted and must not overlap: " + render(tokens)
			);
		}
		return tokens;
	}

	std::vector<DecodedToken> tokensOf(
		CompilerUnderTest& c, const Opened& opened, std::string_view content
	) {
		return tokensOf(c, opened.main_uri, content);
	}

	void assertLine(
		const std::vector<DecodedToken>& tokens, lsp::Uint line, std::string_view expected
	) {
		const auto actual = renderNames(tokens, line);
		assertTrue(
			actual == expected,
			"Names of line " + std::to_string(line) + "\n\t\texpected: " + std::string(expected)
		        + "\n\t\tactual:   " + actual
		);
	}

	/**
	 * @brief The diagnostics of `uri`, computed the way the server does after `didOpen` and
	 * `didChange`: `openDocument` alone publishes nothing.
	 */
	std::vector<lsp::Diagnostic> diagnosticsOf(CompilerUnderTest& c, const lsp::Uri& uri) {
		c.compiler.publishDiagnostics(uri);
		auto it = c.session.pushed.find(uri);
		assertTrue(
			it != c.session.pushed.end(),
			"The queried file must always be published: " + uri.toString()
		);
		return it->second;
	}

	static std::string renderDiagnostics(const std::vector<lsp::Diagnostic>& diagnostics) {
		std::string rendered;
		for (const auto& diagnostic: diagnostics)
			rendered += "\n\t\t" + std::to_string(diagnostic.range.start.line) + ":"
			          + std::to_string(diagnostic.range.start.character) + " "
			          + textOf(diagnostic.message);
		return rendered;
	}

	/**
	 * @brief Guards a test against passing for the wrong reason: a snippet that does not compile
	 * is classified lexically, and most lexical types look like a semantic `variable`.
	 */
	void requireClean(CompilerUnderTest& c, const lsp::Uri& uri) {
		auto diagnostics = diagnosticsOf(c, uri);
		assertTrue(
			diagnostics.empty(),
			"Precondition: the snippet must compile without diagnostics. Fix the snippet, not the "
			"classifier:"
		        + renderDiagnostics(diagnostics)
		);
	}

	void requireErrors(CompilerUnderTest& c, const lsp::Uri& uri) {
		assertFalse(
			diagnosticsOf(c, uri).empty(), "Precondition: the snippet must have diagnostics"
		);
	}

	void legendTest() {
		auto legend = duck_ls::semanticTokensLegend();

		assertTrue(
			legend.tokenTypes.size() == static_cast<usize>(TokenType::MAX_VALUE),
			"Every standard token type must be in the legend"
		);
		for (usize i = 0; i < legend.tokenTypes.size(); i++)
			assertTrue(
				legend.tokenTypes.at(i) == typeName(static_cast<TokenType>(i)),
				"Index " + std::to_string(i) + " must name the type it encodes, was "
			        + legend.tokenTypes.at(i)
			);

		assertTrue(
			legend.tokenModifiers.size() == static_cast<usize>(TokenModifier::MAX_VALUE),
			"Every standard modifier must be in the legend"
		);
		for (usize i = 0; i < legend.tokenModifiers.size(); i++)
			assertTrue(
				modifierNames(lsp::Uint{ 1 } << i) == "[" + legend.tokenModifiers.at(i) + "]",
				"Bit " + std::to_string(i) + " must name the modifier it encodes, was "
			        + legend.tokenModifiers.at(i)
			);
	}

	/**
	 * @brief Keywords, literals, operators and built-in types are left to the client's grammar.
	 */
	void onlyNamesAreReportedTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun main() -> i64 = {\n"
		      "    var s = \"abc\";\n"
		      "    return 40 + 2;\n"
		      "}\n";
		auto opened = openPackage(c, "only_names", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 0, "main:function[declaration]");
		assertLine(tokens, 1, "s:variable[declaration]");
		assertLine(tokens, 2, "");
		assertLine(tokens, 3, "");
	}

	void functionsAndParametersTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun add(a: i64, b: i64) -> i64 = { return a + b; }\n"
		      "fun main() -> i64 = {\n"
		      "    var total: i64 = add(1, 2);\n"
		      "    return total;\n"
		      "}\n";
		auto opened = openPackage(c, "functions", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(
			tokens,
			0,
			"add:function[declaration] a:parameter[declaration] b:parameter[declaration] "
			"a:parameter b:parameter"
		);
		assertLine(tokens, 1, "main:function[declaration]");
		assertLine(tokens, 2, "total:variable[declaration] add:function");
		assertLine(tokens, 3, "total:variable");
	}

	/**
	 * @brief A name is classified by what it resolves to, not by its text: `n` is a parameter in
	 * `g` and a local variable in `h`. Shadowing would be a stronger test, but the compiler
	 * rejects a parameter shadowing a top-level function.
	 */
	void namesResolveByScopeTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun g(n: i64) -> i64 = { return n; }\n"
		      "fun h() -> i64 = { var n = 1; return n; }\n";
		auto opened = openPackage(c, "scope", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 0, "g:function[declaration] n:parameter[declaration] n:parameter");
		assertLine(tokens, 1, "h:function[declaration] n:variable[declaration] n:variable");
	}

	/**
	 * @brief A namespace keeps its type where it is declared and where it qualifies a name.
	 */
	void namespaceTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "namespace stuff { fun f() -> i64 = { return 1; } }\n"
		      "fun main() -> i64 = { return stuff.f(); }\n";
		auto opened = openPackage(c, "namespace", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 0, "stuff:namespace[declaration] f:function[declaration]");
		assertLine(tokens, 1, "main:function[declaration] stuff:namespace f:function");
	}

	void classMembersTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "class Foo {\n"
		      "    x: i64 = 0;\n"
		      "    fun get() -> i64 = { return x; }\n"
		      "}\n"
		      "fun main() -> i64 = {\n"
		      "    var foo = Foo(7);\n"
		      "    return foo.x + foo.get();\n"
		      "}\n";
		auto opened = openPackage(c, "class", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 0, "Foo:class[declaration]");
		assertLine(tokens, 1, "x:property[declaration]");
		assertLine(tokens, 2, "get:method[declaration] x:property");
		// Known limitation: the callee of a constructor call is its function symbol. Update this
		// line on purpose when that is fixed.
		assertLine(tokens, 5, "foo:variable[declaration] Foo:function");
		assertLine(tokens, 6, "foo:variable x:property foo:variable get:method");
	}

	/**
	 * @brief A constant is a type only when it holds one; both sides are checked so that neither
	 * answer can be hard-coded.
	 */
	void constTypeAndValueTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "const Num: type = i64;\n"
		      "const limit = 10;\n"
		      "fun main() -> Num = { return limit; }\n";
		auto opened = openPackage(c, "const", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 0, "Num:type[declaration]");
		assertLine(tokens, 1, "limit:variable[declaration,readonly]");
		assertLine(tokens, 2, "main:function[declaration] Num:type limit:variable[readonly]");
	}

	void importedModuleTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "import helper;\n"
		      "fun main() -> i64 = { return helper.value(); }\n";
		auto opened = openPackage(
			c, "import", CONTENT, { { "pkg/helper.dk", "fun value() -> i64 = { return 1; }\n" } }
		);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 0, "helper:namespace");
		assertLine(tokens, 1, "main:function[declaration] helper:namespace value:function");
	}

	/**
	 * @brief An assignment is not analysed as a whole, but its operands still are: `p` must come
	 * out as a parameter, which the lexical fallback would never produce.
	 */
	void assignmentTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun set(p: i64) -> i64 = {\n"
		      "    var a: i64 = 0;\n"
		      "    a = p;\n"
		      "    return a;\n"
		      "}\n";
		auto opened = openPackage(c, "assignment", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 2, "a:variable p:parameter");
	}

	/**
	 * @brief The name of a named argument is the callee's parameter, at every call shape: none,
	 * positional, named, and named out of order. It is not a declaration.
	 */
	void namedArgumentsTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun add(a: i64 = 5, b: i64 = 10) = a + b;\n"
		      "\n"
		      "fun main() = {\n"
		      "    add();\n"
		      "    add(2);\n"
		      "    add(2, 3);\n"
		      "\n"
		      "    add(b = 3);\n"
		      "    add(b = 3, a = 2);\n"
		      "}\n";
		auto opened = openPackage(c, "named_arguments", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(
			tokens,
			0,
			"add:function[declaration] a:parameter[declaration] b:parameter[declaration] "
			"a:parameter b:parameter"
		);
		assertLine(tokens, 2, "main:function[declaration]");
		assertLine(tokens, 3, "add:function");
		assertLine(tokens, 4, "add:function");
		assertLine(tokens, 5, "add:function");
		assertLine(tokens, 7, "add:function b:parameter");
		assertLine(tokens, 8, "add:function b:parameter a:parameter");
	}

	/**
	 * @brief Asserts that no token on lines `first` to `last` is reported as a namespace.
	 *
	 * For code the classifier does not handle yet: such names must be left to the grammar, not
	 * given a guessed type.
	 */
	void assertNoNamespace(const std::vector<DecodedToken>& tokens, lsp::Uint first, lsp::Uint last) {
		for (const auto& token: tokens)
			assertTrue(
				token.line < first || token.line > last || token.type != TokenType::Namespace,
				"Line " + std::to_string(token.line) + ": `" + token.text
			        + "` must not be a namespace: " + render(tokens)
			);
	}

	/**
	 * @brief A class used as a type is not a namespace. The type annotation is not classified
	 * yet, so the grammar colours it; the rest of the line still is.
	 */
	void classAsTypeIsNotANamespaceTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "class Foo {\n"
		      "    x: i64 = 0;\n"
		      "}\n"
		      "fun take(r: Foo) -> i64 = r.x;\n";
		auto opened = openPackage(c, "class_as_type", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(
			tokens, 3, "take:function[declaration] r:parameter[declaration] r:parameter x:property"
		);
	}

	/**
	 * @brief A `match` is one expression whose cases the classifier does not visit yet: none of
	 * its names may come out as a namespace, and the code after it is classified again.
	 */
	void matchIsNotANamespaceTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun pick(v: i64 | bool, q: i64) -> i64 = {\n"
		      "    var out: i64 = 0;\n"
		      "    match (v) {\n"
		      "        case i: i64 = { out = i + q; };\n"
		      "        case _ = {};\n"
		      "    };\n"
		      "    return out + q;\n"
		      "}\n";
		auto opened = openPackage(c, "match", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertNoNamespace(tokens, 2, 5);
		assertLine(tokens, 6, "out:variable q:parameter");
	}

	/**
	 * @brief `as` is a named operator, lexed as an identifier: it must be left to the grammar,
	 * and so must the target type, which the classifier does not visit yet.
	 */
	void castIsNotANamespaceTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "const Num: type = i64;\n"
		      "fun convert(q: i64) -> Num = {\n"
		      "    var n: Num = q as Num;\n"
		      "    return n;\n"
		      "}\n";
		auto opened = openPackage(c, "cast", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 2, "n:variable[declaration] Num:type q:parameter");
	}

	/**
	 * @brief The HOUT of `f()` contains the default argument, whose origin is in the declaration
	 * of `f`. It must not leak into the call, nor block the tokens after it.
	 */
	void defaultArgumentStaysInDeclarationTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "const limit = 1;\n"
		      "fun f(a: i64 = limit) -> i64 = { return a; }\n"
		      "fun main(p: i64) -> i64 = { return f() + p; }\n";
		auto opened = openPackage(c, "default_arg", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(
			tokens,
			1,
			"f:function[declaration] a:parameter[declaration] limit:variable[readonly] "
			"a:parameter"
		);
		assertLine(
			tokens, 2, "main:function[declaration] p:parameter[declaration] f:function p:parameter"
		);
	}

	/**
	 * @brief The package parses, so it is analysed; one expression fails its analysis. Only the
	 * expression goes unreported.
	 */
	void typeErrorDegradesOnlyItsExpressionTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun add(a: i64) -> i64 = { return a; }\n"
		      "fun main() -> i64 = { return missing + add(1); }\n"
		      "fun after(p: i64) -> i64 = { return p; }\n";
		auto opened = openPackage(c, "type_error", CONTENT);
		requireErrors(c, opened.main_uri);
		const auto diagnostics_before = diagnosticsOf(c, opened.main_uri).size();
		auto       tokens             = tokensOf(c, opened, CONTENT);

		// Semantic before the error: proves the package was analysed at all.
		assertLine(tokens, 0, "add:function[declaration] a:parameter[declaration] a:parameter");
		// Current behaviour: one unresolved name leaves the whole expression unreported, `add`
		// included.
		assertLine(tokens, 1, "main:function[declaration]");
		// Semantic after the error: the failure must not leak into later expressions.
		assertLine(tokens, 2, "after:function[declaration] p:parameter[declaration] p:parameter");

		// Classifying must not report errors of its own.
		assertTrue(
			diagnosticsOf(c, opened.main_uri).size() == diagnostics_before,
			"Requesting tokens must not add diagnostics"
		);
	}

	/**
	 * @brief A failed expression is not split into sub-expressions analysed on their own. Out of
	 * context `stuff` is a namespace used as a value and `f` is not in scope at all, so splitting
	 * misclassifies them and adds errors the compiler never reports.
	 */
	void failedExpressionIsNotSplitTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "namespace stuff { fun f() -> i64 = { return 1; } }\n"
		      "fun main() -> i64 = {\n"
		      "    var v = fluff + stuff.f();\n"
		      "    return 0;\n"
		      "}\n";
		auto opened = openPackage(c, "not_split", CONTENT);
		requireErrors(c, opened.main_uri);
		const auto diagnostics_before = diagnosticsOf(c, opened.main_uri).size();
		auto       tokens             = tokensOf(c, opened, CONTENT);

		assertLine(tokens, 2, "v:variable[declaration]");
		assertTrue(
			diagnosticsOf(c, opened.main_uri).size() == diagnostics_before,
			"Requesting tokens must not add diagnostics"
		);
	}

	/**
	 * @brief A package that does not parse is not analysed, so the server knows nothing about its
	 * names. Opened that way, the client has no tokens to keep, so it gets an empty response.
	 */
	void brokenPackageReportsNothingTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun main() -> i64 = { return 0; }\n"
		      "fun broken( -> i64 = { return 1 }\n";
		auto opened = openPackage(c, "broken", CONTENT);
		requireErrors(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertTrue(tokens.empty(), "Nothing may be reported: " + render(tokens));
	}

	/**
	 * @brief Checks the raw integers against the specification instead of against `decode`, which
	 * is the encoder run backwards and would share its mistakes.
	 */
	void wireFormatTest() {
		auto&          c = under_test;
		constexpr auto CONTENT
		    = "fun f(a: i64) -> i64 = { return a; }\n"
		      "fun g() -> i64 = {\n"
		      "    return f(2);\n"
		      "}\n";
		auto opened = openPackage(c, "wire", CONTENT);
		requireClean(c, opened.main_uri);
		auto answer = c.compiler.semanticTokens(opened.main_uri);
		assertTrue(answer.kind == AnswerKind::Tokens, "An opened document must have tokens");

		constexpr auto FUNCTION  = static_cast<lsp::Uint>(TokenType::Function);
		constexpr auto PARAMETER = static_cast<lsp::Uint>(TokenType::Parameter);
		// Modifiers are a bit set indexed like the legend: `declaration` is bit 0.
		constexpr auto DECL = lsp::Uint{ 1 } << static_cast<lsp::Uint>(TokenModifier::Declaration);
		const std::vector<lsp::Uint> expected{
			0, 4,  1, FUNCTION,  DECL,  // `f` at 0:4: relative to the start of the file
			0, 2,  1, PARAMETER, DECL,  // `a` at 0:6: same line, relative to the start of `f`
			0, 26, 1, PARAMETER, 0,     // `a` at 0:32, a use
			1, 4,  1, FUNCTION,  DECL,  // `g` at 1:4: new line, the column is absolute again
			1, 11, 1, FUNCTION,  0,     // `f` at 2:11, a use
		};
		assertTrue(
			answer.tokens.data == expected,
			"Unexpected data: " + render(decode(answer.tokens, CONTENT))
		);
	}

	/**
	 * @brief A multi-byte string before a name must not shift its column: `decode` reads the text
	 * by code point, so a byte-based column would cover the wrong characters.
	 */
	void columnsCountCodePointsTest() {
		auto& c = under_test;
		// "żółw" spelled in UTF-8 bytes, so that the test does not depend on the encoding of this
		// source file: 4 code points, 7 bytes.
		constexpr auto CONTENT
		    = "fun main(p: i64) -> i64 = { var s = \"\xC5\xBC\xC3\xB3\xC5\x82w\"; return p; }\n";
		auto opened = openPackage(c, "unicode", CONTENT);
		requireClean(c, opened.main_uri);
		auto tokens = tokensOf(c, opened, CONTENT);

		assertLine(
			tokens,
			0,
			"main:function[declaration] p:parameter[declaration] s:variable[declaration] "
			"p:parameter"
		);
	}

	void followsWholeDocumentEditsTest() {
		auto&          c      = under_test;
		constexpr auto BEFORE = "fun main() -> i64 = { return 0; }\n";
		constexpr auto AFTER  = "\nfun other() -> i64 = { return 0; }\n";
		auto           opened = openPackage(c, "whole_edit", BEFORE);

		assertTrue(
			c.compiler
				.updateDocument(
					opened.main_uri,
					2,
					{ lsp::TextDocumentContentChangeWholeDocument{ .text = AFTER } }
				)
				.isOk(),
			"The change must be applied"
		);
		auto tokens = tokensOf(c, opened, AFTER);

		assertLine(tokens, 0, "");
		assertLine(tokens, 1, "other:function[declaration]");
	}

	void followsRangeEditsTest() {
		auto&             c        = under_test;
		constexpr auto    BEFORE   = "fun main() -> i64 = { return 0; }\n";
		constexpr auto    INSERTED = "fun other() -> i64 = { return 1; }\n";
		const std::string after    = std::string(INSERTED) + BEFORE;
		auto              opened   = openPackage(c, "range_edit", BEFORE);

		assertTrue(
			c.compiler
				.updateDocument(
					opened.main_uri,
					2,
					{ lsp::TextDocumentContentChangePartial{
						.range = { .start = { .line = 0, .character = 0 },
						           .end   = { .line = 0, .character = 0 } },
						.text  = INSERTED,
					} }
				)
				.isOk(),
			"The change must be applied"
		);
		auto tokens = tokensOf(c, opened, after);

		assertLine(tokens, 0, "other:function[declaration]");
		assertLine(tokens, 1, "main:function[declaration]");
	}

	/**
	 * @brief Replaces the whole content of `uri` with `text`.
	 */
	void replaceDocument(CompilerUnderTest& c, const lsp::Uri& uri, int version, const char* text) {
		assertTrue(
			c.compiler
				.updateDocument(
					uri, version, { lsp::TextDocumentContentChangeWholeDocument{ .text = text } }
				)
				.isOk(),
			"The change must be applied"
		);
	}

	void assertKeepsPrevious(CompilerUnderTest& c, const lsp::Uri& uri, std::string_view why) {
		const auto kind = c.compiler.semanticTokens(uri).kind;
		assertTrue(
			kind == AnswerKind::KeepPrevious,
			std::string(why)
		        + ": the client must keep its tokens, was: " + std::string(kindName(kind))
		);
	}

	/**
	 * @brief Breaking the package keeps the tokens the client holds instead of recolouring the
	 * whole file; fixing it brings fresh ones, which only happens if the parse result is
	 * invalidated.
	 */
	void recoversWhenPackageParsesAgainTest() {
		auto&          c      = under_test;
		constexpr auto VALID  = "fun main() -> i64 = { return 0; }\n";
		constexpr auto BROKEN = "fun main() -> i64 = { return 0; }\nfun ( \n";
		auto           opened = openPackage(c, "recover", VALID);
		assertLine(tokensOf(c, opened, VALID), 0, "main:function[declaration]");

		replaceDocument(c, opened.main_uri, 2, BROKEN);
		assertKeepsPrevious(c, opened.main_uri, "Broken after an analysis");

		replaceDocument(c, opened.main_uri, 3, VALID);
		assertLine(tokensOf(c, opened, VALID), 0, "main:function[declaration]");
	}

	/**
	 * @brief The client only has something to keep once it was sent an analysis since the
	 * document was opened: before that, and after the document is reopened, the fallback is
	 * sent instead.
	 */
	void keepsPreviousOnlyAfterAnAnalysisTest() {
		auto&          c      = under_test;
		constexpr auto VALID  = "fun main() -> i64 = { return 0; }\n";
		constexpr auto BROKEN = "fun main() -> i64 = { return 0; }\nfun ( \n";
		auto           opened = openPackage(c, "keep_previous", BROKEN);

		auto tokens = tokensOf(c, opened, BROKEN);
		assertTrue(tokens.empty(), "Nothing may be reported: " + render(tokens));

		replaceDocument(c, opened.main_uri, 2, VALID);
		assertLine(tokensOf(c, opened, VALID), 0, "main:function[declaration]");

		replaceDocument(c, opened.main_uri, 3, BROKEN);
		assertKeepsPrevious(c, opened.main_uri, "Broken after an analysis");

		assertTrue(c.compiler.closeDocument(opened.main_uri).isOk(), "The document must close");
		c.compiler.openDocument(opened.main_uri, "duckling", 4, BROKEN);
		tokens = tokensOf(c, opened, BROKEN);
		assertTrue(tokens.empty(), "Nothing may be reported: " + render(tokens));
	}

	/**
	 * @brief A parse error in another file of the package stops the analysis of this one too, so
	 * this document keeps its tokens as well.
	 */
	void brokenOtherFileKeepsPreviousTest() {
		auto&          c = under_test;
		constexpr auto MAIN
		    = "import helper;\n"
		      "fun main() -> i64 = { return helper.value(); }\n";
		constexpr auto HELPER = "fun value() -> i64 = { return 1; }\n";
		auto           opened = openPackage(c, "other_file", MAIN, { { "pkg/helper.dk", HELPER } });
		const auto     helper_uri = opened.workspace.uriOf("pkg/helper.dk");
		assertLine(
			tokensOf(c, opened, MAIN),
			1,
			"main:function[declaration] helper:namespace value:function"
		);

		c.compiler.openDocument(helper_uri, "duckling", 1, HELPER);
		replaceDocument(c, helper_uri, 2, "fun value( -> i64 = { return 1; }\n");
		assertKeepsPrevious(c, opened.main_uri, "Another file of the package broken");
	}

	/**
	 * @brief The classification of a use depends on another file: renaming the function there
	 * must change it here.
	 */
	void followsEditsInAnotherFileTest() {
		auto&          c = under_test;
		constexpr auto MAIN
		    = "import helper;\n"
		      "fun main() -> i64 = { return helper.value(); }\n";
		constexpr auto HELPER  = "fun value() -> i64 = { return 1; }\n";
		constexpr auto RENAMED = "fun renamed() -> i64 = { return 1; }\n";
		auto           opened = openPackage(c, "cross_file", MAIN, { { "pkg/helper.dk", HELPER } });
		const auto     helper_uri = opened.workspace.uriOf("pkg/helper.dk");

		assertTrue(
			typeAt(tokensOf(c, opened, MAIN), 1, "value") == TokenType::Function,
			"Before the edit `value` resolves to the function"
		);

		c.compiler.openDocument(helper_uri, "duckling", 1, HELPER);
		assertTrue(
			c.compiler
				.updateDocument(
					helper_uri, 2, { lsp::TextDocumentContentChangeWholeDocument{ .text = RENAMED } }
				)
				.isOk(),
			"The change must be applied"
		);

		auto tokens = tokensOf(c, opened, MAIN);
		assertTrue(
			typeAt(tokens, 1, "value") != TokenType::Function,
			"After the rename `value` must no longer be a function: " + render(tokens)
		);
	}

	void unknownDocumentTest() {
		auto&                      c = under_test;
		duck_ls_test::VfsWorkspace workspace(uniqueName("unknown"));
		assertTrue(
			c.compiler.semanticTokens(workspace.uriOf("nowhere/nothing.dk")).kind
		        == AnswerKind::NoDocument,
			"A document outside of every package has no tokens"
		);
		assertTrue(
			c.compiler.semanticTokens(lsp::Uri::parse("untitled:Untitled-1")).kind
		        == AnswerKind::NoDocument,
			"An unsupported URI has no tokens"
		);
	}
};

TESTER_COMMON_MAIN("/src/compiler/lsp_interface/tests/");
