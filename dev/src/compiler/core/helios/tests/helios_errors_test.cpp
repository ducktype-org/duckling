// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <driver/test_utils.hpp>
#include <frontend/module_tree/module_id.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/module_tree/module_tree_builder.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/variable.hpp>
#include <frontend/pst_parser/elements/hierarchy/expr_holders.hpp>
#include <helios/errors/control_flow_leaves_initializer.hpp>
#include <helios/errors/default_argument_uses_parameter.hpp>
#include <helios/mangler/mangler.hpp>
#include <helios/queries/queries.hpp>
#include <helios/test_utils/helios_test_utils.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/expressions/errors.hpp>
#include <helios_private/hout_creation/expressions/function_calls/errors.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/pointers/box.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/logger.hpp>
#include <diagnostic/stable_position.hpp>
#include <filesystem/file.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/entry/with_context_do.hpp>
#include <query_framework/internal/query_errors.hpp>
#include <query_framework/query_result.hpp>
#include <tester/tester.hpp>

#include <regex>
#include <sstream>

using namespace compiler;

class HeliosErrorsTests: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS HeliosErrorsTests

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(testErrorLogging);
		TESTER_ADD_TEST(testMutabilityErrors);
		TESTER_ADD_TEST(testBlockExprOutsideFunctionBody);
		TESTER_ADD_TEST(testDefaultArgumentUsesParameter);
		TESTER_ADD_TEST(testGlobalMethodHasNoSelf);
		TESTER_ADD_TEST(testMainReturnErrors);
		TESTER_ADD_TEST(testCopyabilityErrors);
		TESTER_ADD_TEST(testFunctionValueErrors);
		TESTER_ADD_TEST(testCoercionErrors);
		TESTER_ADD_TEST(testOptionalErrors);
		TESTER_ADD_TEST(testClassErrors);
		TESTER_ADD_TEST(testBracketOperatorErrors);

		// This test has some strange side effects. Putting it before `testErrorLogging` causes
		// the tests to fail.
		TESTER_ADD_TEST(testDuplicatedDefinitions);

		TESTER_ADD_TEST(testErrorLoggingExpandStatements);
		TESTER_ADD_TEST(testErrorLoggingCyclicErrors);
		TESTER_ADD_TEST(testErrorLoggingTemplates);
		TESTER_ADD_TEST(testTemplateArgumentDeductionErrors);
		TESTER_ADD_TEST(testPointerCastErrors);
		TESTER_ADD_TEST(testPtrOfErrors);
		TESTER_ADD_TEST(testMoveOperandErrors);
		TESTER_ADD_TEST(testCopyMoveErrors);
		TESTER_ADD_TEST(testBackendDependentAttributeErrors);
		TESTER_ADD_TEST(testCSymbolNameAttributeErrors);
		TESTER_ADD_TEST(testCompTimeEvaluationErrors);
		TESTER_ADD_TEST(testFloatRemainderError);

		TESTER_ADD_TEST(testManglingErrors);
		TESTER_ADD_TEST(testErrorBadExpr);
		TESTER_ADD_TEST(testDiagnosticErrorsCorrectness);
		TESTER_ADD_TEST(testInteractiveTypeKeepsWrittenAliasName);
		TESTER_ADD_TEST(testUnsupportedAccessErrors);
		TESTER_ADD_TEST(testNullElementsAfterSyntaxErrors);
		TESTER_ADD_TEST(testParseErrorsFailModule);
		TESTER_ADD_TEST(testUsingImportErrors);
		TESTER_ADD_TEST(testNameUsedAsOperator);
		TESTER_ADD_TEST(testNameUsedAsUnaryOperator);
		TESTER_ADD_TEST(testStatementsOutsideFunctions);
		TESTER_ADD_TEST(testExpressionsOutsideFunctions);
		TESTER_ADD_TEST(testDeclarationsInsideFunctions);
		TESTER_ADD_TEST(testMissingReturnPointsAtName);
		TESTER_ADD_TEST(testRuntimeStaticArrayType);
		TESTER_ADD_TEST(testChainLookupErrors);
		TESTER_ADD_TEST(testModuleAsValueOrType);
		TESTER_ADD_TEST(testKeywordNotAValue);
		TESTER_ADD_TEST(testInvalidCharacterLiteralHighlight);
	}

protected:
	void beforeAll() override {
		fs::FilePath artifacts_path = fs::FileManager::createRandomTempDirectory().getFilePath();
		auto         init_result
		    = compiler::driver::test_utils::initializeCompilerForTests({}, artifacts_path);
		assertTrue(init_result.status().isOk(), "Compiler initialization failed");
	}

private:
	/**
	 * @brief Helper function that check for HELIOS compilation
	 * errors.
	 *
	 * The messages of the query context and of `parse_loggers` are counted together. The
	 * `present_phrases` are checked to be present in the logged error messages in the given
	 * order, the parse messages coming first.
	 *
	 * @param logged_msg_count Expected number of logged error messages.
	 * @param present_phrases List of phrases that should be present in the logged errors in order.
	 * @param expect_errors If false, the logged messages must not contain any error.
	 * @param parse_loggers Parser (PST) loggers whose messages are counted too.
	 */
	void checkForError(
		const std::vector<std::string_view>&  present_phrases,
		u64                                   logged_msg_count,
		bool                                  expect_errors = true,
		const std::vector<CRef<dia::Logger>>& parse_loggers = {}
	) {
		auto logger = query::Context::dumpToOneLoggerAndClear();

		std::stringstream logged_messages;
		bool              has_errors = logger->hasErrors();
		u64               msg_count  = logger->messageCount();
		for (const auto& parse_logger: parse_loggers) {
			has_errors = has_errors or parse_logger->hasErrors();
			msg_count += parse_logger->messageCount();
			parse_logger->terminalPrint(logged_messages);
		}
		logger->terminalPrint(logged_messages);
		// std::cerr << "Logged messages:\n" << logged_messages.str() << "\n";

		if (expect_errors)
			assertTrue(has_errors or logged_msg_count == 0, "Expected errors to be logged.");
		else
			assertFalse(has_errors, "Expected no errors to be logged.");

		assertEqual(
			msg_count,
			logged_msg_count,
			"Expected logged message count to be " + std::to_string(logged_msg_count) + ", but got "
		        + std::to_string(msg_count)
		);
		size_t      current_pos = 0;
		std::string logged_str  = logged_messages.str();
		for (const auto& phrase: present_phrases) {
			size_t found_pos = logged_str.find(phrase, current_pos);
			assertTrue(
				found_pos != std::string::npos,
				"Expected logged messages to contain phrase in order: " + std::string(phrase)
			);
			if (found_pos != std::string::npos) current_pos = found_pos + phrase.length();
		}
	}

	/**
	 * @brief Helper function that check for HELIOS compilation
	 * errors in a module with given content, when compiling it to HOUT module.
	 *
	 * It creates a virtual file from the `module_content` argument
	 * and creates a module tree from it every function call.
	 * The `present_phrases` are checked to be present in the logged
	 * error messages in the given order. Parse errors of the module are counted and checked
	 * together with the errors logged by HELIOS, see @ref checkForError.
	 *
	 * @param module_content The content of the module main source file.
	 * @param logged_msg_count Expected number of logged error messages.
	 * @param present_phrases List of phrases that should be present in the logged errors in order.
	 */
	void checkForErrorOnCompileModule(
		std::string_view                     module_content,
		const std::vector<std::string_view>& present_phrases,
		u64                                  logged_msg_count,
		bool                                 expect_failure = true
	) {
		frontend::ModuleID module_id = frontend::createModuleTreeFromContents(module_content);

		auto result = query::entryPoint<helios::QueryModuleHOUT>(module_id);

		if (expect_failure)
			assertTrue(result->hasFailed(), "Expected HOUT query to fail for module content.");
		std::vector<CRef<dia::Logger>> parse_loggers;
		query::utils::withContextDo([&](query::Context& ctx) {
			parse_loggers = helios::test_utils::getParseLoggersOfModuleTree(ctx, module_id);
		});
		checkForError(present_phrases, logged_msg_count, true, parse_loggers);
	}

	void testMissingReturnPointsAtName() {
		// `noReturn` is declared on line 2 of the module, and the error points at its name.
		checkForErrorOnCompileModule(
			R"(
				fun noReturn(b: bool) -> i64 = {
					if (b) return 1;
				}
			)",
			{ "The function `noReturn` is missing a return statement", ".dk:2:9" },
			1
		);
	}

	/**
	 * @brief A module used as a value or as a type is reported with an error, it does not panic.
	 */
	void testModuleAsValueOrType() {
		const auto check = [&](std::string_view source, std::string_view message) {
			const auto package_id  = base::StrID(base::generateRandomString(32));
			const auto make_module = [&](std::string_view name, std::string_view contents) {
				auto builder = frontend::StandardModuleTreeBuilder::create();
				builder->setPackageID(package_id);
				builder->setName(base::StrID(name));
				builder->setMainSourceFile(
					fs::FileManager::createRandomVirtualFile(contents, ".dk")
				);
				return builder;
			};
			auto module = make_module("root", source);
			module->addSubmodule(make_module("other", "const a: i64 = 1;")->finalize());

			auto result
			    = query::entryPoint<helios::QueryModuleHOUT>(module->finalize()->getModuleID());
			assertTrue(result->hasFailed(), "Expected HOUT query to fail for module content.");
			checkForError({ message }, 1);
		};

		check(
			"import other; fun main() -> i32 = { let r = other; return 0i32; }",
			"Type `module` cannot be copied."
		);
		check("import other; var x: other;", "Type `module` cannot be converted to type `type`.");
	}

	/**
	 * @brief A keyword that is not a value, used where an expression is expected, names the
	 * keyword.
	 */
	void testKeywordNotAValue() {
		checkForErrorOnCompileModule(
			"fun a(a: fun(i32)) = {}",
			{ "`fun` is a keyword, so it cannot be used as a value or a type.",
			  "a value or a type is expected here" },
			1
		);
		checkForErrorOnCompileModule(
			"fun a(a: class(i32)) = {}",
			{ "`class` is a keyword, so it cannot be used as a value or a type." },
			1
		);
		checkForErrorOnCompileModule(
			"fun main() -> i32 = { let x = Set; return 0i32; }",
			{ "`Set` is a keyword, so it cannot be used as a value or a type." },
			1
		);
	}

	/**
	 * @brief The highlight covers the whole character literal, quotes included, also when it or
	 * the text before it is not ASCII.
	 */
	void testInvalidCharacterLiteralHighlight() {
		const auto check = [&](std::string_view source, std::string_view expected_snippet) {
			const frontend::ModuleID module_id = frontend::createModuleTreeFromContents(source);
			assertTrue(
				query::entryPoint<helios::QueryModuleHOUT>(module_id)->hasFailed(),
				"Expected HOUT query to fail for module content."
			);

			const auto logger = query::Context::dumpToOneLoggerAndClear();
			assertEqual(logger->messageCount(), usize{ 1 }, "Expected exactly one message.");
			std::stringstream logged_messages;
			logger->terminalPrint(logged_messages);
			const std::string text
			    = std::regex_replace(logged_messages.str(), std::regex("\x1b\\[[0-9;]*m"), "");
			assertTrue(
				text.contains("Character literal must contain exactly one character."),
				base::strConcat("Expected the invalid character literal error, got:\n", text)
			);
			assertTrue(
				text.contains(expected_snippet),
				base::strConcat("Expected:\n", expected_snippet, "\ngot:\n", text)
			);
		};

		check(
			"fun main()->i32='ż' as i32;",
			"1 | fun main()->i32='ż' as i32;\n"
			"  |                 ^^^ here\n"
		);
		check(
			"fun main() -> i32 = { let s = \"żółw\"; return 'ż' as i32; }",
			"1 | fun main() -> i32 = { let s = \"żółw\"; return 'ż' as i32; }\n"
			"  |                                              ^^^ here\n"
		);
		// A wide character takes two terminal columns.
		check(
			"fun main() -> i32 = '中' as i32;",
			"1 | fun main() -> i32 = '中' as i32;\n"
			"  |                     ^^^^ here\n"
		);
	}

	/**
	 * @brief A name accessed in a chain that is not found, or found but not callable, says what
	 * it was searched in.
	 */
	void testChainLookupErrors() {
		checkForErrorOnCompileModule(
			R"(namespace N { const a: i64 = 1; } fun main() -> i32 = N.nope;)",
			{ "Namespace `N` has no member `nope`." },
			1
		);
		checkForErrorOnCompileModule(
			R"(class K { global s: i64 = 1; } const R = ref K; fun main() -> i32 = R.s;)",
			{ "is a reference type, only a direct type has static members." },
			1
		);
		checkForErrorOnCompileModule(
			R"(template(a: i64) namespace T { const c: i64 = a; } fun main() -> i32 = T.c;)",
			{ "Template `T` has no members, give it its parameters first, like `T[...]`." },
			1
		);
		checkForErrorOnCompileModule(
			R"(namespace N { const a: i64 = 1; } fun main() -> i32 = N();)",
			{ "Namespace `N` cannot be called." },
			1
		);
		checkForErrorOnCompileModule(
			R"(template(a: i64) class C { v: i64 = a; } fun main() -> i32 = C().v;)",
			{ "Template `C` cannot be called before it is given its parameters, like "
			  "`C[...](...)`." },
			1
		);
		checkForErrorOnCompileModule(
			R"(class K {
				   public v: i64 = 0;
				   private global fun hidden() -> i64 = 1;
			   }
			   fun main() -> i32 = K.hidden();)",
			{ "Accessed value is not visible from here." },
			1
		);
		// A function has no members, the lookup in its type used to end the compilation.
		checkForErrorOnCompileModule(
			R"(fun f() -> i64 = 1; fun main() -> i32 = f.x;)",
			{ "Value of type `funptr() -> i64` has no member `x`." },
			1
		);
		checkForErrorOnCompileModule(
			R"(fun f() -> i64 = 1; fun main() -> i32 = f.x();)",
			{ "Value of type `funptr() -> i64` has no member `x`." },
			1
		);
		checkForErrorOnCompileModule(
			R"(fun f() -> i64 = 1; fun main() -> i32 = { let g = f; return g.x; })",
			{ "Value of type `funptr() -> i64` has no member `x`." },
			1
		);
		// Not even a generated one, which a function type does not support.
		checkForErrorOnCompileModule(
			R"(fun f() -> i64 = 1; fun main() -> i32 = { f.toString(); return 0i32; })",
			{ "Value of type `funptr() -> i64` has no member `toString`." },
			1
		);
	}

	void testRuntimeStaticArrayType() {
		checkForErrorOnCompileModule(
			R"(fun main() -> i32 = { let r = i64[1]; return 0i32; })",
			{ "Creating a static array type at runtime is not supported yet." },
			1
		);
	}

	void testBlockExprOutsideFunctionBody() {
		checkForErrorOnCompileModule(
			R"(fun foo(a: i64 = { if (true) return 2; 1 }) -> i64 = a;)",
			{ "`return` cannot jump out of a default argument." },
			1
		);
		checkForErrorOnCompileModule(
			R"(fun foo(a: i64 = ({ break; 1 }) + 1) -> i64 = a;)",
			{ "`break` cannot jump out of a default argument." },
			1
		);
		// A loop condition belongs to the loop around the loop, which is outside the argument.
		checkForErrorOnCompileModule(
			R"(fun foo(a: i64 = { while ({ continue; true }) {} 1 }) -> i64 = a;)",
			{ "`continue` cannot jump out of a default argument." },
			1
		);
		checkForErrorOnCompileModule(
			R"(fun foo(a: i64 = { while Inner(true) { break Outer; } 1 }) -> i64 = a;)",
			{ "`break` cannot jump out of a default argument." },
			1
		);
		checkForErrorOnCompileModule(
			R"(class A { x: i64 = { continue; 1 }; } fun foo() = { var a: A; })",
			{ "`continue` cannot jump out of a field initializer." },
			1
		);
		checkForErrorOnCompileModule(
			R"(const C: i64 = { return 3; 1 }; fun foo() -> i64 = C;)",
			{ "`return` cannot jump out of a const initializer." },
			1
		);
	}

	void testDefaultArgumentUsesParameter() {
		const auto check = [&](std::string_view code, std::string_view parameter) {
			const std::string message
			    = std::format("A default argument cannot use the parameter `{}`.", parameter);
			checkForErrorOnCompileModule(code, { message }, 1);
		};
		check("fun f(a: i64, b: i64 = a) -> i64 = b;", "a");
		check("fun f(a: i64 = b, b: i64 = 2i64) -> i64 = a;", "b");
		check("fun f(a: i64, b: i64 = { var t: i64 = a; t }) -> i64 = b;", "a");
		check("class K { var v: i64 = 3i64; fun m(b: i64 = v) -> i64 = b; }", "self");

		// Locals of the default argument and globals are fine.
		checkForErrorOnCompileModule(
			"var g: i64 = 2i64; fun f(a: i64, b: i64 = { var t: i64 = g; t }) -> i64 = a + b;",
			{},
			0,
			false
		);
	}

	void testGlobalMethodHasNoSelf() {
		// A global method has no `self`, so it cannot reach a non-global field.
		checkForErrorOnCompileModule(
			R"(class G {
				   var g: u32 = 0u32;
				   global fun next() -> u32 = { return g; }
			   })",
			{ "`g` is an instance member, but there is no `self` here." },
			1
		);
		checkForErrorOnCompileModule(
			R"(class G {
				   var g: u32 = 0u32;
				   global fun next() -> u32 = { return self.g; }
			   })",
			{ "Symbol 'self' not found in lookup" },
			1
		);
		// Nor call a non-global method without an object.
		checkForErrorOnCompileModule(
			R"(class G {
				   var g: u32 = 0u32;
				   fun inst() -> u32 = { return g; }
				   global fun next() -> u32 = { return inst(); }
			   })",
			{ "`inst` is an instance member, but there is no `self` here." },
			1
		);
	}

	/**
	 * @brief Like `checkForErrorOnCompileModule`, but the module must compile, and only warnings
	 * may be logged.
	 *
	 * @param module_content The content of the module main source file.
	 * @param present_phrases List of phrases that should be present in the warnings in order.
	 * @param logged_msg_count Expected number of logged warnings.
	 */
	void checkForWarningOnCompileModule(
		std::string_view                     module_content,
		const std::vector<std::string_view>& present_phrases,
		u64                                  logged_msg_count
	) {
		frontend::ModuleID module_id = frontend::createModuleTreeFromContents(module_content);

		auto result = query::entryPoint<helios::QueryModuleHOUT>(module_id);

		assertFalse(result->hasFailed(), "Expected HOUT query to succeed for module content.");
		checkForError(present_phrases, logged_msg_count, false);
	}

	/**
	 * Generic error logging tests.
	 * Add additional test cases for more specific categories.
	 */
	void testErrorLogging() {
		// ============================ No operator found ============================
		{
			checkForErrorOnCompileModule(
				R"(fun a() = true + false;)",
				{ "Call failed because none of the candidates accepts the given arguments" },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun a() = 'c' + 1000;)",
				{
					"Call failed because none of the candidates accepts the given arguments",
					"type funptr(char, u8) -> char.",
					"given argument type `i64` cannot be converted to the expected type `"
					"u8`.",
					"type funptr(u8, char) -> char.",
					"given argument type `char` cannot be converted to the expected type `"
					"u8`.",
				},
				1
			);
			checkForErrorOnCompileModule(
				R"(fun a() = -true;)", { "Call failed because no matching functions were found." }, 1
			);
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var x: i64 = 0;
					x++;
					return 0i32;
				}
			)",
				{ "Call failed because no matching functions were found." },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun -(n: i64) -> i64 = n;)",
				{ "Unary operator declarations must specify either `prefix` or `suffix`." },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun suffix +(lhs: i64, rhs: i64) -> i64 = lhs;)",
				{ "Unary operator declarations must take exactly one operand.",
				  "expected 1 operand, but 2 are declared" },
				1
			);
			checkForErrorOnCompileModule(
				R"(
					class Number {
						value: i64;
						fun -() -> i64 = 0;
					}
				)",
				{ "Unary operator declarations must specify either `prefix` or `suffix`." },
				1
			);
			checkForErrorOnCompileModule(
				R"(
					class Number {
						value: i64;
						fun suffix +(rhs: i64) -> i64 = rhs;
					}
				)",
				{ "Unary operator declarations must take exactly one operand.",
				  "expected 1 operand, but 2 are declared, including `self` as the first" },
				1
			);
			checkForErrorOnCompileModule(
				R"(
					fun contains(a: i64, b: i64) -> bool = true;
					fun main() -> i32 = {
						let x = 1 contains 2;
						return 0i32;
					}
				)",
				{ "`contains` cannot be used as an infix operator because no matching declaration "
				  "is "
				  "marked `infix`.",
				  "Found `contains` declared without `infix`.",
				  "write `infix` before the name to allow `a contains b`" },
				1
			);
			checkForErrorOnCompileModule(
				R"(
					class Number {
						value: i64;
						fun has(a: i64) -> bool = true;
					}
					fun main() -> i32 = {
						let n = Number(1);
						let x = n has 2;
						return 0i32;
					}
				)",
				{ "`has` cannot be used as an infix operator because no matching declaration is "
				  "marked `infix`.",
				  "Found `has` declared without `infix`.",
				  "write `infix` before the name to allow `a has b`" },
				1
			);
			{
				// Inside its own class, a method is found both by the scope lookup and by the
				// method lookup, but it must be reported only once.
				const frontend::ModuleID module_id = frontend::createModuleTreeFromContents(R"(
					class Bag {
						x: i64;
						fun contains(item: i64) -> bool = self.x == item;
						fun check() -> bool = self contains 1;
					}
				)");
				assertTrue(
					query::entryPoint<helios::QueryModuleHOUT>(module_id)->hasFailed(),
					"Expected HOUT query to fail for module content."
				);
				std::stringstream logged_messages;
				query::Context::dumpToOneLoggerAndClear()->terminalPrint(logged_messages);
				const std::string      logged_str = logged_messages.str();
				const std::string_view note       = "Found `contains` declared without `infix`.";
				usize                  note_count = 0;
				for (usize pos = logged_str.find(note); pos != std::string::npos;
				     pos       = logged_str.find(note, pos + note.size()))
					note_count++;
				assertEqual(note_count, usize{ 1 }, "Expected exactly one note per declaration.");
			}
			// Operators take one or two operands. The pointer counts the `self` operand of methods.
			constexpr std::string_view BINARY_ARITY
			    = "Binary operator declarations must take exactly two operands.";
			checkForErrorOnCompileModule(
				R"(fun prefix +*() -> i64 = 0;)",
				{ "Unary operator declarations must take exactly one operand.",
				  "expected 1 operand, but 0 are declared" },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun infix contains(a: i64) -> bool = true;)",
				{ BINARY_ARITY, "expected 2 operands, but 1 is declared" },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun infix +*(a: i64, b: i64, c: i64) -> i64 = a;)",
				{ BINARY_ARITY, "expected 2 operands, but 3 are declared" },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun +*(a: i64, b: i64, c: i64) -> i64 = a;)",
				{ BINARY_ARITY, "expected 2 operands, but 3 are declared" },
				1
			);
			checkForErrorOnCompileModule(
				R"(
					class Number {
						value: i64;
						fun infix has(a: i64, b: i64) -> bool = true;
					}
				)",
				{ BINARY_ARITY,
				  "expected 2 operands, but 3 are declared, including `self` as the first" },
				1
			);
			checkForErrorOnCompileModule(
				R"(
					class Number {
						value: i64;
						fun +*(a: i64, b: i64) -> i64 = a;
					}
				)",
				{ BINARY_ARITY,
				  "expected 2 operands, but 3 are declared, including `self` as the first" },
				1
			);
			// Static methods have no `self` operand.
			checkForErrorOnCompileModule(
				R"(
					class Number {
						value: i64;
						global fun +*(a: i64, b: i64, c: i64) -> i64 = a;
					}
				)",
				{ BINARY_ARITY, "expected 2 operands, but 3 are declared" },
				1
			);
			// A symbolic operator without parameters and without a fixity could have been meant as
			// either a unary or a binary operator, so the error accepts either operand count.
			checkForErrorOnCompileModule(
				R"(fun +*() -> i64 = 0;)",
				{ "Operator declarations must take at least one operand.",
				  "expected 1 or more operands, but 0 are declared" },
				1
			);
			// An identifier operator is still an ordinary function, so it collides with a plain
			// function of the same signature.
			checkForErrorOnCompileModule(
				R"(
					fun foo(a: i64, b: i64) -> i64 = a;
					fun infix foo(a: i64, b: i64) -> i64 = b;
				)",
				{ "Symbol 'foo' is already defined.", "Previous declaration here." },
				1
			);
		}

		// ============================ Function calls ============================
		{
			checkForErrorOnCompileModule(
				R"(
				fun a(x: i32) -> i64 = 0;
				fun b() = a(1.0);
			)",
				{ "given argument type `f64` cannot be converted",
				  "Function declared here.",
				  ".dk:2:9\n" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fundecl a(x: i32) -> i32;
				fun b() = a(1.0);
			)",
				{ "given argument type `f64` cannot be converted",
				  "Function declared here.",
				  ".dk:2:13\n" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class P {
					x: i64;
					fun m(y: i32) = {}
				}
				fun b() = {
					var p = P(x=1);
					p.m(1.0);
				}
			)",
				{ "given argument type `f64` cannot be converted",
				  "Function declared here.",
				  ".dk:4:10\n" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class Point{x: i64;}
				fun a() = {
					var p = Point(x=1.0);
				}
			)",
				{ "given argument type `f64` cannot be converted" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun a() = {
					b(1,2,3);
				}
			)",
				{ "Call failed because no matching functions were found." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class MyClass {}

				fun MyClass() -> i64 = {
					return 1;
				}

				# Error, we have multiple callable candidates for MyClass,
				# and not all of them are functions (one is a class, which
				# requires further lookup to call its constructor).
				let a: i64 = MyClass();
			)",
				{ "Found a combination of function and non-function callables" },
				1
			);

			// A parameter is not declared by a statement, but it still gets a candidate note.
			checkForErrorOnCompileModule(
				R"(
				fun bits(value: i32) -> i32 = value;
				fun emit(bits: i32) -> i32 = bits(bits);
			)",
				{ "Found a combination of function and non-function callables",
				  "Candidate defined here.",
				  "Candidate defined here." },
				1
			);

			// The generated `toString` has no PST element, so its note names it without a position.
			checkForErrorOnCompileModule(
				R"(
				class D {
					v: i64 = 1;
					global fun toString(x: i64) -> i64 = x;
				}
				fun main() -> i32 = {
					var d = D();
					var s = d.toString();
					return 0i32;
				}
			)",
				{ "Found a combination of function and non-function callables",
				  "Candidate defined here.",
				  "Candidate `toString` has no source location." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				# Test case: Ambiguous call due to multiple coercion matches
				fun foo(x: i64) -> i64 = {
					return 1;
				}

				fun foo(x: f64) -> i64 = {
					return 2;
				}

				fun foo(x: i32) -> i64 = {
					return 3;
				}

				fun get_i16() -> i16 = {
					return 42i16;
				}

				var AMBIGUOUS_COERCION_CALL: i64 = foo(get_i16());
			)",
				{ "Call failed due to ambiguous overload resolution",
				  "Found coercible candidate",
				  "Candidate failed to match" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun ambiguous() -> i64 = {
					return 1;
				}

				fun ambiguous(x: i64 = 42) -> i64 = {
					return 2;
				}

				# This call should fail: both functions match exactly
				var AMBIGUOUS_CALL: i64 = ambiguous();
			)",
				{ "ambiguous overload resolution", "Found exact candidate." },
				1
			);
		}

		// =========================== Method call errors ===========================
		{
			checkForErrorOnCompileModule(
				R"(
				class MyClass {
					dummy: i64 = 0; # to avoid ZST

					fun method(x: i64) = {
						return x + 1;
					}
				}
				fun main() = {
					var obj = MyClass();
					return obj.method(1.0);
				}
			)",
				{ "The given argument type `f64` cannot be converted to the expected type `i64`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class MyClass {
					dummy: i64 = 0; # to avoid ZST

					fun method(x: i64) = {
						return x + 1;
					}
				}
				fun main() = {
					var obj = MyClass();
					return obj.method();
				}
			)",
				{ "The call is missing a required argument with no default value." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class MyClass {
					dummy: i64 = 0; # to avoid ZST

					fun method(x: i64) = {
						return x + 1;
					}

					fun method(x: f64) = {
						return x + 1.0;
					}
				}
				fun main() = {
					var obj = MyClass();
					return obj.method("abc");
				}
			)",
				{ "Call failed because none of the candidates accepts the given arguments." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun foo(x: i64) = {
					return x + 1;
				}

				class MyClass {
					a: i64 = 0;

					fun foo(x: i64) = {
						return x + 1;
					}

					fun goo(x: i64) = {
						return foo(x);
					}
				}
				fun main() = {
					var obj = MyClass();
					return obj.goo(1);
				}
			)",
				{ "Found a combination of function and non-function callables in a call "
				  "expression." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class Point {
					x:i64;y:i64;

					fun Point() = {}

					fun foo() = {
						let a = Point(1, 2);
					}
				}
			)",
				{ "Found a combination of function and non-function callables in a call "
				  "expression." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class MyClass {
					x:i64 = 0;

					fun foo() = {
						return self.goo(5);
					}
				}
			)",
				{ "Value of type `ref MyClass` has no member `goo`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class MyClass {
					x:i64 = 0;

					fun foo(a:i64 = 0.5) = {
						return a;
					}
				}
			)",
				{ "Type `f64` cannot be converted to type `i64`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class MyClass {
					x:i64 = 0;

					MyClass.copy(let other: MyClass) = {
						return MyClass(1);
					}
				}
			)",
				{ "A copy constructor's parameter must be a reference to its own class "
				  "`MyClass`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class MyClass {
					x:i64 = 0;

					MyClass.copy(other: ref MyClass, a: i64) = {
						return MyClass(1);
					}
				}
			)",
				{ "A copy constructor must declare exactly one parameter: a reference to the "
				  "object being copied." },
				1
			);
		}

		// ============================ Typecheck errors ============================
		{
			checkForErrorOnCompileModule(
				R"(fun a() -> i64 = 1.0;)", { "Type `f64` cannot be converted to type `i64`." }, 1
			);

			checkForErrorOnCompileModule(
				R"(
				fun example(x: i64) = {
					if (x > 0) {
						return x; # this is i64
					}
					else {
						return 0.5; # this is f64
					}
				}
			)",
				{ "no explicit return type and inconsistent return statements" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var x: i32 = 0;
					var y: i64 = 1;
					x += y;
				}
			)",
				{ "Type `i64` cannot be converted to type `i32`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() = {
					var arr: i32[5];
					arr["index"] = 1;
				}
			)",
				{ "Type `str` cannot be converted to type `i64`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() = {
					var static_arr: i64[2];
					for (x: f32 in static_arr) {}
				}
			)",
				{ "Cannot coerce collection element type 'i64' to iterator type 'f32'." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				const unitType: type = ();

				fun foo(u: ()) -> () = {
				    return u;
				}

				fun main() -> i32 = {
					foo(unitType);
					return 0i32;
				}
			)",
				{ "The given argument type `type` cannot be converted to the expected type "
				  "`()`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun bad() = {
				    return;
				    return 0;
				}

				fun main() -> i32 = {
					return 0i32;
				}
			)",
				{ "inconsistent return statements" },
				1
			);

			// `void` is uninhabited, so a function returning it must never return. Reaching the
			// end of the body contradicts that, and the error says which annotation was meant.
			checkForErrorOnCompileModule(
				R"(
				fun neverReturns() -> void = {
					if (true) return neverReturns();
				}

				fun main() -> i32 = {
					return 0i32;
				}
			)",
				{ "has return type `void`, so it must never return, "
				  "but it can reach the end of its body" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
					fun main() = {
						var i: i64 = 0;
						var u: u64 = i;
					}
				)",
				{ "Type `i64` cannot be converted to type `u64`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() = {
					var a: i32 = 42i32;
					var b: box i32 = a; # `new` should be here
				}
			)",
				{ "Type `i32` cannot be converted to type `box i32`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() = {
					var a: i32 = 42i32;
					var r: ref i32 = &a;
					var b: box i32 = r; # `new` should be here
				}
			)",
				{ "Type `ref i32` cannot be converted to type `box i32`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() = {
					var a: i64 = 3;
					let r: ref i64 = &a;
					let num: i64 = if (a == 0) then a else r;
				}
			)",
				{ "the `then` branch is `i64` and the `else` branch is `ref i64`." },
				1
			);
			checkForErrorOnCompileModule(
				R"(
				class A { x: i64; }
				class B { y: i64; }
				fun main() = {
					let a: i64 = 3;
					let v = if (a == 0) then A(1) else B(2);
				}
			)",
				{ "the `then` branch is `A` and the `else` branch is `B`." },
				1
			);
		}

		// ========================== Lexer errors ==========================

		checkForErrorOnCompileModule(
			R"(
				fun main() -> i32 = {
					var a = 1kg;
					return 0i32;
				}
			)",
			{ "Numeric literal with an unknown type specifier." },
			1
		);

		// ========================== Parsing errors ==========================

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					if Loop <= 1 { # no parenthesis around condition
					
					}
				}
			)",
			{ "Expected an expression starting with `(`." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					while true { # no parenthesis around condition
					}
				}
			)",
			{ "Expected an expression starting with `(`." },
			1
		);

		// ========================== Comp time errors ==========================
		{
			checkForErrorOnCompileModule(
				R"(
				const a: f64 = 1.0 / 0.0;
				fun main() -> i32 = 0i32;
			)",
				{ "Division", "zero" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var x = 1;
					const y = x;
   					return 0i32;
				}
			)",
				{ "cannot be evaluated at compile-time", "const y = x" },
				1
			);
		}

		// ========================== Default initialization errors ==========================
		{
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var x: ref i64;
					return 0i32;
				}
			)",
				{ "Type `ref i64` cannot be default initialized" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var x: box i64;
					return 0i32;
				}
			)",
				{ "Type `box i64` cannot be default initialized" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class Inner { non_defaultable: ref i64; }
				class Outer { inner: Inner; }

				fun main() -> i32 = {
					var o: Outer;
					return 0i32;
				}
			)",
				{ "Type `Outer` cannot be default initialized" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class Inner { non_defaultable: ref i64; }

				fun main() -> i32 = {
				var arr: Inner[2];
					return 0i32;
				}
			)",
				{ "Type `Inner[2]` cannot be default initialized" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				template(T: type)
				class L { v: T; }

				fun main() = {
					var l: L;
					l.v = 123;
				}
			)",
				{ "cannot be converted to type `type`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class Inner { non_defaultable: ref i64; }

				fun main() -> i32 = {
					var tup: (Inner, i64);
					return 0i32;
				}
			)",
				{ "Type `(Inner, i64)` cannot be default initialized" },
				1
			);

			// A field with an initialising value does not hide another field of the same type
			// without one, whichever comes first.
			checkForErrorOnCompileModule(
				R"(
				var value: i64 = 1;
				class Inner { non_defaultable: ref i64; }
				class Outer {
					initialized: Inner = Inner(value);
					uninitialized: Inner;
				}

				fun main() -> i32 = {
					var o: Outer;
					return 0i32;
				}
			)",
				{ "Type `Outer` cannot be default initialized" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				var value: i64 = 1;
				class Inner { non_defaultable: ref i64; }
				class Outer {
					uninitialized: Inner;
					initialized: Inner = Inner(value);
				}

				fun main() -> i32 = {
					var o: Outer;
					return 0i32;
				}
			)",
				{ "Type `Outer` cannot be default initialized" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				var value: i64 = 1;
				class Inner { non_defaultable: ref i64; }
				class Wrapper { initialized: Inner = Inner(value); }
				class Outer {
					wrapper: Wrapper;
					uninitialized: Inner;
				}

				fun main() -> i32 = {
					var o: Outer;
					return 0i32;
				}
			)",
				{ "Type `Outer` cannot be default initialized" },
				1
			);
		}


		// ============================ Variant errors ============================
		{
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var v: i32 | i32 = 1;
					return 0i32;
				}
			)",
				{ "Variant type lists type `i32` more than once." },
				1
			);

			// Alternatives are told apart by their underlying type alone, so differing only in
			// the reference kind is a duplicate too.
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var v: i32 | ref i32 = 1;
					return 0i32;
				}
			)",
				{ "Variant type lists type `i32` more than once." },
				1
			);

			// ============================ Match errors ============================
			//
			// `Holder` owns a box, which makes it - and every variant listing it - non-trivially
			// copyable and non-trivially destructible. Matching such a variant by value takes
			// its ownership, which is what the cases then have to account for.
			constexpr std::string_view HOLDER = "class Holder { p: box i32; }\n";

			// A match over a borrowed variant: the payloads stay owned by the subject.
			const auto check_ref_match_error
			    = [&](std::string_view body, const std::vector<std::string_view>& phrases) {
					  checkForErrorOnCompileModule(
						  base::strConcat(
							  HOLDER,
							  "fun f(v: ref (Holder | f32)) -> i64 = { var r: i64 = ",
							  body,
							  " return r; }"
						  ),
						  phrases,
						  1
					  );
				  };

			// A match that owns its subject: every payload has to be moved out of the variant.
			const auto check_owning_match_error
			    = [&](std::string_view body, const std::vector<std::string_view>& phrases) {
					  checkForErrorOnCompileModule(
						  base::strConcat(
							  HOLDER,
							  "fun f(v: Holder | f32) -> i64 = { var r: i64 = ",
							  body,
							  " return r; }"
						  ),
						  phrases,
						  1
					  );
				  };

			// Only variants can be matched, and never through a box.
			checkForErrorOnCompileModule(
				"fun f(v: i64) -> i64 = { var r: i64 = match (v) { case _ = 0; }; return r; "
				"}",
				{ "`match` on a non-variant type. Got `i64`." },
				1
			);
			checkForErrorOnCompileModule(
				base::strConcat(
					HOLDER,
					"fun f(v: box (Holder | f32)) -> i64 = "
					"{ var r: i64 = match (v) { case _ = 0; }; return r; }"
				),
				{ "`match` cannot look through a box. Got `box (Holder | f32)`." },
				1
			);

			// A borrowing case cannot bind a box payload.
			check_ref_match_error(
				"match (v) { case b : box Holder = 1; case _ = 0; };",
				{ "This `match` only borrows its subject, so a case cannot take a `box` payload "
				  "out of it." }
			);

			// The constraint has to name one of the alternatives.
			check_ref_match_error(
				"match (v) { case x : i64 = 1; case _ = 0; };",
				{ "Failed to find the alternative of the variant for `i64" }
			);

			// Alternatives are told apart by their underlying type, so `f32` and `ref f32` name
			// the same one.
			check_ref_match_error(
				"match (v) { case x : f32 = 1; case y : ref f32 = 2; case _ = 0; };",
				{ "Alternative `ref f32` is matched by more than one case." }
			);

			// The subject is only borrowed, so an owning payload cannot be bound by value.
			check_ref_match_error(
				"match (v) { case x : Holder = 1; case _ = 0; };",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `Holder` "
				  "out of `ref Holder`" }
			);

			// Matching by value takes the variant's ownership, so it has to be given up
			// explicitly.
			check_owning_match_error(
				"match (v) { case x : Holder = 1; case y : f32 = 0; };",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `Holder | f32`" }
			);

			// The payload is moved out of the variant and into the case, so a case of an owning
			// match cannot borrow it.
			check_owning_match_error(
				"match (move v) { case x : ref Holder = 1; case y : f32 = 0; };",
				{ "Failed to find the alternative of the variant for `ref Holder`",
				  "The type has to match exactly the variant alternative." }
			);

			// A wildcard binds nothing, so the payloads it covers would never be destroyed.
			check_owning_match_error(
				"match (move v) { case _ = 0; };",
				{ "A bare `case _` binds nothing, so the payload it covers would never be "
				  "destroyed, "
				  "and the alternative `Holder` it covers has a destructor." }
			);

			// Every case yields the match's value, so they all have to agree on its type, and
			// the cases together have to cover the variant.
			check_ref_match_error(
				"match (v) { case x : ref Holder = 1; case y : f32 = 1i32; };",
				{ "All `match` cases have to be of the same type" }
			);
			check_ref_match_error(
				"match (v) { case x : f32 = 1; };",
				{ "`match` is not exhaustive: it covers 1 of 2 alternatives" }
			);

			// A binding needs a type constraint to know which alternative it names.
			check_ref_match_error(
				"match (v) { case x = 0; };", { "Match pattern bindings without a type constraint" }
			);

			// Literal patterns are not supported yet.
			check_ref_match_error(
				"match (v) { case 1 = 0; case _ = 1; };", { "Match pattern kind: Value Pattern." }
			);
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var v: i32 | f32 = 1i32;
					var r: i64 = match (v) {
						case x : i32 = x;
						case _ = true;
					};
					return 0i32;
				}
			)",
				{ "All `match` cases have to be of the same type,"
				  " but this one is `bool` while an earlier one is `i32`." },
				1
			);
		}

		// ============================ Static Arrays ============================
		{
			checkForErrorOnCompileModule(
				R"(
				fun main(n: i64) = {
					var arr: i32[n];
				}
			)",
				{ "Expression cannot be evaluated at compile-time." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				const ARR_TYPE = i32[10.5];
			)",
				{ "Type `f64` cannot be converted to type `i64`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				const ARR_TYPE = i32[-2];
			)",
				{ "Static array size must be a non-negative integral value." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() = {
					var arr: i32[5];
					var x = arr[1, 2];
				}
			)",
				{ "Array index/size must be exactly one expression" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() = {
					var arr: i32[5];
					arr["index"] = 1;
				}
			)",
				{ "Type `str` cannot be converted to type `i64`." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				const NOT_A_TYPE = 10;
				const ARR = NOT_A_TYPE[5];
			)",
				{ "Index operator base must be indexable." },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				const ARR = [42, "is the answer"];
			)",
				{ "Invalid array element type. Expected `i64`, but got `str`. "
				  "All array elements must be of the same type." },
				1
			);
		}

		// ========================= Not-yet-implemented errors =========================
		{
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					defer 1;
				}
			)",
				{ "Feature not implemented", "defer" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					while (true) {
						redo;
					}
				}
			)",
				{ "Feature not implemented", "redo" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					for (i in 0) { }
				}
			)",
				{ "Feature not implemented", "for", "for non-array type: i64" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					fun foo() = 0;
				}
			)",
				{ "Feature not implemented", "Nested", "function" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class A { fun foo() = 0; }

				fun main() -> i32 = {
					return 0i32;
				}
			)",
				{ "Feature not implemented", "zero-sized classes" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
				fun main() -> i32 = {
					var a: L;
					var b = a;
					return 0i32;
				}
			)",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `L`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
				class U { list: L; }
				class T { u: U; }

				fun main() -> i32 = {
					var a: T;
					var b = a;
					return 0i32;
				}
			)",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `T`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
				fun foo(list: L) -> i64 = {
				    return 1;
				}
				fun main() -> i32 = {
					var list: L;
				    foo(list);
				    return 0i32;
				}
			)",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `L`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
				fun foo(list: ref L) -> i64 = {
				    var list_copy: L = list;
				    return 0;
				}
				fun main() -> i32 = {
				    var list: L;
				    foo(&list);
				    return 0i32;
				}
			)",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `L`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
				class U { list: L; }
				class T { u: U }
				fun main() -> i32 = {
					var a: T;
				    var b = a.u.list; 
					return 0i32;
				}
			)",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `L`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
				class U { list: L; }
				class T { u: U }
				fun main() -> i32 = {
					var list: L;
					var a: T = T(U(&list));
					return 0i32;
				}
			)",
				{ "Cannot implicitly copy a value of non-trivially-copyable type `L`" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				template(a: i64 = 2)
				namespace N { }

				fun main() -> i32 = {
					N[];
					return 0i32;
				}

			)",
				{ "Feature not implemented", "Default values" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				template(a: i64 = 2)
				var b = a;

			)",
				{ "Feature not implemented" },
				1
			);
		}

		// ============================ Other errors ============================
		{
			checkForErrorOnCompileModule(
				R"(fun a() = 100000000000000000000000;)",
				{ "Numeric literal value is out of the range" },
				1
			);
			// An error about a negative literal points at its `-` too.
			checkForErrorOnCompileModule(
				R"(fun a() = -9223372036854775809;)",
				{ "Numeric literal value is out of the range" },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun a() = -129i8;)",
				{ "Literal doesn't fit in the declared signed integer type." },
				1
			);
			// A hex or binary literal is a value, not a bit pattern, so it does not wrap around.
			checkForErrorOnCompileModule(
				R"(fun a() = 0x80i8;)",
				{ "Literal doesn't fit in the declared signed integer type." },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun a() = -0b10000001i8;)",
				{ "Literal doesn't fit in the declared signed integer type." },
				1
			);
			checkForErrorOnCompileModule(
				R"(fun a() = 1000i8;)",
				{ "Literal doesn't fit in the declared signed integer type." },
				1
			);

			// An unsuffixed literal is an `i64` or an `f64`. It does not convert implicitly into a
			// narrower type, even when its value fits.
			checkForErrorOnCompileModule(
				R"(var a: u8 = 200;)", { "Type `i64` cannot be converted to type `u8`." }, 1
			);
			checkForErrorOnCompileModule(
				R"(var a: i32 = 5;)", { "Type `i64` cannot be converted to type `i32`." }, 1
			);
			checkForErrorOnCompileModule(
				R"(var a: f32 = 0.5;)", { "Type `f64` cannot be converted to type `f32`." }, 1
			);
			checkForErrorOnCompileModule(
				R"(fun f(c: bool, x: i32) = { if (c) { return x; } return 0; })",
				{ "no explicit return type and inconsistent return statements" },
				1
			);
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					let z = "This is an unknown escape sequence: \c";
					return 0i32;
				}
			)",
				{ "Escape sequence `\\c` is not recognised." },
				1
			);
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					let formatString = f"This is an unknown escape sequence: \c";
					return 0i32;
				}
			)",
				{ "Escape sequence `\\c` is not recognised." },
				1
			);
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					let x = 1;
					let formatString = f"This is one: {notX}.\c";
					return 0i32;
				}
			)",
				// @TODO: #2817 Enable errors once they are all reported.
				{ "Symbol 'notX' not found" /*, "Escape sequence `\\c` is not recognised."*/ },
				1 /*2*/
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var n = 42;
                    if (true) {
                        var n = 24;
						n + 1;
                    }
				}
			)",
				{ "Variable declaration shadows a previous declaration.", "Previous declaration:" },
				1
			);

			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					if () {}
					return 0i32;
				}
			)",
				{ "Expected an expression here, but got: the end of the statement." },
				1
			);

			// A parse error does not hide the HELIOS errors of the rest of the module.
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					if () {}
					return 0i32;
				}

				fun foo() -> i64 = {
					return "a";
				}
			)",
				{ "Expected an expression here, but got: the end of the statement.",
				  "Type `str` cannot be converted to type `i64`." },
				2
			);

			checkForErrorOnCompileModule(
				R"(
				import foo;

				let x = foo.z;
			)",
				{ "Module not found." },
				1
			);

			// Blocks are having correct scopes
			checkForErrorOnCompileModule(
				R"(
				block globals {
					var x = 0;
				}
				fun main() = {
					{
						var x = 20;
					};
					block inner {
						var x = 30;
					}
					x;
				}
			)",
				{ "Symbol", "not found" },
				1
			);
		}
	}

	void testMutabilityErrors() {
		const auto assignment_error = [&](const std::string_view module) {
			checkForErrorOnCompileModule(
				module, { "Left side of assignment can't be immutable." }, 1
			);
		};
		const auto access_error
		    = [&](const std::string_view module, const std::string_view phrase) {
				  checkForErrorOnCompileModule(module, { phrase }, 1);
			  };

		// ============================ Declared places ============================
		assignment_error(R"(fun f() = { let x: i64 = 0; x = 1; })");
		assignment_error(R"(fun f() = { let x = 0; x = 1; })");
		assignment_error(R"(fun f() = { let x: i64 = 0; x += 1; })");
		assignment_error(R"(fun f() = { let x: i64 = 0; x -= 1; })");
		assignment_error(R"(fun f() = { const c: i64 = 1; c = 2; })");
		assignment_error(R"(
			let G: i64 = 1;
			fun f() = { G = 2; }
		)");
		assignment_error(R"(
			const C: i64 = 1;
			fun f() = { C = 2; }
		)");
		assignment_error(R"(fun f(let x: i64) = { x = 10; })");

		checkForErrorOnCompileModule(
			R"(fun f() = { let x: i64; })", { "Immutable variables must have an initial value." }, 1
		);

		checkForErrorOnCompileModule(R"(const g: i64;)", { "A const must have a value." }, 1);

		// ============================ Fields and elements ============================
		assignment_error(R"(
			class S { x: i64 = 0; }
			fun f() = { let s = S(); s.x = 1; }
		)");
		assignment_error(R"(
			class S { let x: i64 = 0; }
			fun f() = { var s = S(); s.x = 1; }
		)");
		assignment_error(R"(
			class Inner { x: i64 = 0; }
			class Outer { inner: Inner = Inner(); }
			fun f() = { let o = Outer(); o.inner.x = 1; }
		)");
		assignment_error(R"(fun f() = { let arr: i64[2] = [1, 2]; arr[0] = 5; })");
		assignment_error(R"(fun f(let arr: i64[2]) = { arr[0] = 5; })");

		// ============================ Iterators and bindings ============================
		assignment_error(R"(
			fun f() = {
				let arr: i64[2] = [1, 2];
				for (let e in arr) { e = 5; }
			}
		)");
		assignment_error(R"(
			fun f(v: i64 | bool) = match (v) {
				case let i : i64 = { i = 10; };
				case _ = {};
			};
		)");

		// ============================ References ============================
		// Only a `ref mut` may be written through.
		assignment_error(R"(fun f(r: ref i64) = { r = 7; })");
		assignment_error(R"(
			fun f() = {
				var a: i64 = 1;
				let r: ref i64 = &a;
				r = 5;
			}
		)");
		// A reference taken to a place that may not be changed may not write.
		access_error(
			R"(
				fun set(r: ref mut i64) = { r = 7; }
				fun f() = { let a: i64 = 1; set(&a); }
			)",
			"`ref i64` over to `ref mut i64`"
		);
		access_error(
			R"(fun f() = { let a: i64 = 1; var r: ref mut i64 = &a; })",
			"`ref i64` over to `ref mut i64`"
		);
		access_error(R"(fun f(r: ref i64) -> ref mut i64 = r;)", "`ref i64` over to `ref mut i64`");
		// A `ref` and a `ref mut` branch common type to `ref`.
		access_error(
			R"(
				fun f(c: bool, r: ref i64) = {
					var a: i64 = 1;
					let t: ref mut i64 = if c then &a else r;
				}
			)",
			"`ref i64` over to `ref mut i64`"
		);
		access_error(
			R"(
				fun set(r: ref mut i64) = { r = 7; }
				fun f(c: bool, r: ref i64) = { var a: i64 = 1; set(if c then &a else r); }
			)",
			"`ref i64` over to `ref mut i64`"
		);

		// ============================ Pointers and slices ============================
		// Only a `ptr mut`, `manyptr mut`, `cptr mut` or `slice mut` may be written through.
		assignment_error(R"(fun f(p: ptr i64) = { *p = 5; })");
		assignment_error(R"(fun f(m: manyptr i64) = { m[0] = 5; })");
		assignment_error(R"(fun f(c: cptr i64) = { c[0] = 5; })");
		assignment_error(R"(fun f(s: slice i64) = { s[0] = 5; })");
		access_error(
			R"(fun f() = { let a: i64 = 1; var p: ptr mut i64 = ptrof a; })",
			"`ptr i64` over to `ptr mut i64`"
		);
		access_error(R"(fun f(p: ptr i64) -> ptr mut i64 = p;)", "`ptr i64` over to `ptr mut i64`");
		access_error(
			R"(fun f(s: slice i64) -> slice mut i64 = s;)", "`slice i64` over to `slice mut i64`"
		);
		// An element reached through a read-only view is read-only, so is a pointer to it.
		access_error(
			R"(fun f(m: manyptr i64) -> ptr mut i64 = ptrof m[0];)",
			"`ptr i64` over to `ptr mut i64`"
		);

		// ============================ Methods ============================
		// Only a `mut fun` may change its `self`.
		assignment_error(R"(
			class S {
				x: i64 = 0;
				fun bump() = { x = 1; }
			}
		)");
		assignment_error(R"(
			class A {
				let y: i64 = 2;
				mut fun setY() = { y = 10; }
			}
		)");
		// A `mut fun` may not be called on a place that may not be changed.
		access_error(
			R"(
				class S {
					x: i64 = 0;
					mut fun bump() = { x = 1; }
				}
				fun f() = { let s = S(); s.bump(); }
			)",
			"`S` over to `ref mut S`"
		);
		access_error(
			R"(
				class S {
					x: i64 = 0;
					mut fun bump() = { x = 1; }
				}
				fun f(s: ref S) = { s.bump(); }
			)",
			"`ref S` over to `ref mut S`"
		);
		access_error(
			R"(
				class S {
					x: i64 = 0;
					mut fun bump() = { x = 1; }
					fun get() -> i64 = { bump(); return x; }
				}
			)",
			"`ref S` over to `ref mut S`"
		);

		assignment_error(R"(
			class S {
				x: i64 = 0;
				fun at() -> ref i64 = &x;
				mut fun at() -> ref mut i64 = &x;
			}
			fun f() = { let s = S(); s.at() = 5; }
		)");
	}

	/**
	 * @brief Errors of the bracket operators of a class: their specifiers and visibility.
	 */
	void testBracketOperatorErrors() {
		// The bracket operators are called on a value, so they cannot be static.
		checkForErrorOnCompileModule(
			R"( class C {
					v: i64 = 0;
					global fun ()(x: i64) -> i64 = x;
				}
				fun main() -> i32 = 0i32; )",
			{ "Operator `()` cannot be a static method." },
			1
		);

		// An operator hidden by its visibility is reported as such.
		checkForErrorOnCompileModule(
			R"( class C {
					public v: i64 = 0;
					private fun [](i: i64) -> i64 = i;
				}
				fun main() -> i32 = {
					var c = C();
					return c[1];
				} )",
			{ "Accessed value is not visible from here.", "Found declaration:" },
			1
		);

		// A class value without a `()` operator cannot be called.
		checkForErrorOnCompileModule(
			R"( class C {
					v: i64 = 0;
				}
				fun main() -> i32 = {
					var c = C();
					return c(1);
				} )",
			{ "cannot be called, because it is not a function." },
			1
		);
	}

	/**
	 * @brief Errors of the members of a class: their specifiers, their visibility and the names
	 * that a class does not declare at all.
	 */
	void testClassErrors() {
		// ==================== Duplicated member specifiers ====================
		{
			// A member carries at most one visibility specifier, and the error fails the module.
			checkForErrorOnCompileModule(
				R"( class C {
						public private x: i64 = 0;
					}
					fun main() -> i32 = {
						return 0i32;
					} )",
				{ "Class visibility specifier is duplicated with another one." },
				1
			);

			// Repeating the same visibility is an error too.
			checkForErrorOnCompileModule(
				R"( class Rec {
						public public count: i64;
					}
					fun main() -> i32 = 0i32; )",
				{ "Class visibility specifier is duplicated with another one." },
				1
			);

			// The same holds for a method. Both the class data and the method's declaration read
			// its specifiers, so the error is logged by each of them.
			checkForErrorOnCompileModule(
				R"( class C {
						public public fun get() -> i64 = 0;
					}
					fun main() -> i32 = 0i32; )",
				{ "Class visibility specifier is duplicated with another one.",
				  "Class visibility specifier is duplicated with another one." },
				2
			);

			// A member is either global or not, so `global` cannot be repeated either.
			checkForErrorOnCompileModule(
				R"( class C {
						public global global y: i64 = 0;
					}
					fun main() -> i32 = {
						return 0i32;
					} )",
				{ "Class global specifier is duplicated with another one." },
				1
			);
		}

		// ==================== Members hidden by their visibility ====================
		{
			// Reached through the type, which is the path that reports the declaration as well.
			checkForErrorOnCompileModule(
				R"( class C {
						public v: i64 = 1;
						private global hidden: i64 = 2;
					}
					fun main() -> i32 = {
						var x: i64 = C.hidden;
						return 0i32;
					} )",
				{ "Accessed value is not visible from here.", "Found declaration:" },
				1
			);

			// Reached through a value of the type.
			checkForErrorOnCompileModule(
				R"( class C {
						public v: i64 = 1;
						private hidden: i64 = 2;
					}
					fun main() -> i32 = {
						var c: C = C(1, 2);
						var x: i64 = c.hidden;
						return 0i32;
					} )",
				{ "Accessed value is not visible from here.", "Found declaration:" },
				1
			);

			// A protected member is hidden from a class that does not inherit from the declaring
			// one.
			checkForErrorOnCompileModule(
				R"( class C {
						public v: i64 = 1;
						protected shared: i64 = 2;
					}
					class Unrelated {
						public other: i64 = 3;

						public fun reach(c: ref C) -> i64 = {
							var x: i64 = c.shared;
							return 0;
						}
					}
					fun main() -> i32 = {
						return 0i32;
					} )",
				{ "Accessed value is not visible from here." },
				1
			);
		}

		// ==================== Names a class does not declare ====================
		{
			// A field reached through a value of the class.
			checkForErrorOnCompileModule(
				R"( class C {
						public v: i64 = 1;
					}
					fun main() -> i32 = {
						var c: C = C(1);
						var x: i64 = c.nope;
						return 0i32;
					} )",
				{ "Value of type `C` has no member `nope`." },
				1
			);

			checkForErrorOnCompileModule(
				R"( class C {
						v: i64 = 1;
						fun m() -> i64 = { return 1; }
						fun m(a: i64) -> i64 = { return a; }
					}
					fun main() -> i32 = {
						var c: C = C(1);
						c.m;
						return 0i32;
					} )",
				{ "Variable name is ambiguous" },
				1
			);

			// A static field reached through the class itself.
			checkForErrorOnCompileModule(
				R"( class C {
						public v: i64 = 1;
						public global s: i64 = 2;
					}
					fun main() -> i32 = {
						var x: i64 = C.nope;
						return 0i32;
					} )",
				{ "Type `C` has no static member `nope`." },
				1
			);

			// A static method called on the class itself.
			checkForErrorOnCompileModule(
				R"( class C {
						public v: i64 = 1;

						public global fun sm() -> i64 = {
							return 2;
						}
					}
					fun main() -> i32 = {
						var x: i64 = C.nope();
						return 0i32;
					} )",
				{ "Type `C` has no static member `nope`." },
				1
			);

			// A method called on a value of the class.
			checkForErrorOnCompileModule(
				R"( class C {
						public v: i64 = 1;

						public fun m() -> i64 = {
							return v;
						}
					}
					fun main() -> i32 = {
						var c: C = C(1);
						var x: i64 = c.nope();
						return 0i32;
					} )",
				{ "Value of type `C` has no member `nope`." },
				1
			);
		}
	}

	void testMainReturnErrors() {
		checkForErrorOnCompileModule(
			R"(fun main() -> i64 = { return 0; })", { "main` function must return `i32" }, 1
		);
		checkForErrorOnCompileModule(
			R"(fun main() -> () = {})", { "main` function must return `i32" }, 1
		);
		checkForErrorOnCompileModule(
			R"(fun main() -> ref i32 = {})", { "main` function must return `i32" }, 1
		);
		checkForErrorOnCompileModule(
			R"(fun main() = { return; })", { "return` without a value", "i32" }, 1
		);
		checkForErrorOnCompileModule(
			R"(fun main() = { return "bad"; })", { "str", "cannot be converted to type `i32`" }, 1
		);
	}

	void testFunctionValueErrors() {
		checkForErrorOnCompileModule(
			R"( fun add(a: i64, b: i64) -> i64 = a + b;
			fun main() -> i32 = { let f: funptr(i64) -> i64 = add; return 0i32; } )",
			{ "Type `funptr(i64, i64) -> i64` cannot be converted to type `funptr(i64) -> "
			  "i64`." },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun add(a: i64, b: i64) -> i64 = a + b;
			fun main() -> i32 = { let f = add; return f(1); } )",
			{ "The number of arguments does not match the parameters of the function type." },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun add(a: i64, b: i64) -> i64 = a + b;
			fun main() -> i32 = { let f = add; return f(a = 1, b = 2); } )",
			{ "Named arguments cannot be used in a call through a function value." },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun add(a: i64, b: i64) -> i64 = a + b;
			fun main() -> i32 = { let f = add; return f(1, "x"); } )",
			{ "cannot be converted to type" },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun main() -> i32 = { let n = 3; return n(1); } )",
			{ "A value of type `i64` cannot be called, because it is not a function." },
			1
		);

		// A qualified constant or static field is a value too, not a function.
		checkForErrorOnCompileModule(
			R"( namespace NS { const C: i64 = 3; } fun main() -> i32 = NS.C(); )",
			{ "cannot be called, because it is not a function." },
			1
		);
		checkForErrorOnCompileModule(
			R"( class K { public global c: i64 = 1; } fun main() -> i32 = K.c(); )",
			{ "cannot be called, because it is not a function." },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun add(a: i64, b: i64) -> i64 = a + b;
			fun main() -> i32 = { add = add; return 0i32; } )",
			{ "Left side of assignment must be addressable location" },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun add(a: i64, b: i64) -> i64 = a + b;
			fun main() -> i32 = { let r = &add; return 0i32; } )",
			{ "Tried to reference a temporary" },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun pass(r: ref i64) -> ref i64 = r;
			fun main() -> i32 = { let x = 1; let r = &pass(&x); return 0i32; } )",
			{ "Tried to reference a temporary",
			  "The value is a `ref i64` already, so it can be passed without the `&`." },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun inc(x: i64) -> i64 = x + 1;
			fun main() -> i32 = { let f: (i64) -> i64 = inc; return 0i32; } )",
			{ "Type `funptr(i64) -> i64` cannot be converted to type `(i64) -> i64`." },
			1
		);

		checkForErrorOnCompileModule(
			R"( @builtin("size_of") fundecl type_size(v: type) -> i64;
			fun main() -> i32 = { let f = type_size; return 0i32; } )",
			{ "A builtin or non-default ABI function cannot be used as a value." },
			1
		);

		checkForErrorOnCompileModule(
			R"( extern("C") fundecl abs(n: i32) -> i32;
			fun main() -> i32 = { let f = abs; return 0i32; } )",
			{ "A builtin or non-default ABI function cannot be used as a value." },
			1
		);

		checkForErrorOnCompileModule(
			R"( fun show(x: i64) = { builtin_output_i64(x); }
			fun main() -> i32 = { let f: funptr(i64) = show; return 0i32; } )",
			{ "`funptr` must be followed by `-> <result type>`" },
			1
		);
	}

	void testCopyabilityErrors() {
		const std::string_view msg
		    = "Cannot implicitly copy a value of non-trivially-copyable type `L`";

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun main() -> i32 = {
				var a: L;
				var b: L = a;
				return 0i32;
			} )",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun main() -> i32 = {
				var a: L;
				var b = a;
				return 0i32;
			} )",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			class H { l: L; }
			fun main() -> i32 = {
				var h: H;
				var b: L = h.l;
				return 0i32;
			} )",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun main() -> i32 = {
				var arr: L[2];
				var b: L = arr[0];
				return 0i32;
			} )",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun main() -> i32 = {
				var a: L;
				var b: box L = new a;
				return 0i32;
			} )",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun f(r: ref L) -> i64 = {
				var b: L = r;
				return 0;
			})",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun f(bl: box L) -> i64 = {
				var x: L = bl;
				return 0;
			})",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun foo(x: L) -> i64 = 0;
			fun main() -> i32 = {
				var a: L;
				foo(a);
				return 0i32;
			} )",
			{ msg },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun main() -> i32 = {
				var t: (i32, L);
				var b: (i32, L) = t;
				return 0i32;
			} )",
			{ "Cannot implicitly copy a value of non-trivially-copyable type "
			  "`(i32, L)`" },
			1
		);
	}

	void testCoercionErrors() {
		constexpr std::string_view CLASS_L
		    = "class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }";

		// ============================ Explicit copy or move ============================
		{
			constexpr std::string_view BY_VALUE
			    = "Cannot implicitly copy a value of non-trivially-copyable type `L`. Use "
			      "`copy` to copy it or `move` to move it.";
			constexpr std::string_view OUT_OF_REF
			    = "Cannot implicitly copy a value of non-trivially-copyable type `L` out of "
			      "`ref L`. Use `copy` to copy it out, `move` cannot move a value out of a "
			      "reference.";
			constexpr std::string_view OUT_OF_BOX
			    = "Cannot implicitly copy a value of non-trivially-copyable type `L` out of "
			      "`box L`. Use `copy` to copy it out, `move` cannot move a value out of a "
			      "reference.";

			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun f(r: ref L) -> L = {
					return r;
				} )"),
				{ OUT_OF_REF },
				1
			);

			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun f(bl: box L) -> L = {
					return bl;
				} )"),
				{ OUT_OF_BOX },
				1
			);

			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun take(l: L) -> i64 = 0;
				fun f(r: ref L) -> i64 = take(r);
			)"),
				{ OUT_OF_REF },
				1
			);

			// A tuple literal hands over each of its elements on its own, so the error names the
			// element and not the whole tuple.
			// @TODO: #3732 This error underlines the whole tuple, not the `a`. Fix it.
			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun main() -> i32 = {
					var a: L;
					var t: (L, i64) = (a, 1);
					return 0i32;
				} )"),
				{ BY_VALUE },
				1
			);

			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun main() -> i32 = {
					var a: L;
					var t: (L, i64) = (a, 1i32);
					return 0i32;
				} )"),
				{ BY_VALUE },
				1
			);

			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun take(t: (L, i64)) -> i64 = 0;
				fun main() -> i32 = {
					var a: L;
					return take((a, 1));
				} )"),
				{ BY_VALUE },
				1
			);

			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun f(r: ref L) -> i64 = {
					var t: (L, i64) = (r, 1);
					return 0;
				} )"),
				{ OUT_OF_REF },
				1
			);

			checkForErrorOnCompileModule(
				base::strConcat(CLASS_L, R"(
				fun f(bl: box L) -> i64 = {
					var t: (L, i64) = (bl, 1);
					return 0;
				} )"),
				{ OUT_OF_BOX },
				1
			);
		}

		// ============================ Ambiguous variant packing ============================
		{
			constexpr std::string_view AMBIGUOUS
			    = "A value of type `u8` fits equally well into many alternatives of `u16 | u32`: "
			      "`u16`, `u32`.";

			checkForErrorOnCompileModule(
				R"( fun main() -> i32 = {
					var v: u16 | u32 = 1u8;
					return 0i32;
				} )",
				{ AMBIGUOUS },
				1
			);

			checkForErrorOnCompileModule(
				R"( fun f(v: u16 | u32) -> i64 = 0;
				fun main() -> i32 = f(1u8);
			)",
				{ AMBIGUOUS },
				1
			);

			checkForErrorOnCompileModule(
				R"( fun main() -> i32 = {
					var t: (u16 | u32, i64) = (1u8, 1);
					return 0i32;
				} )",
				{ AMBIGUOUS },
				1
			);
		}

		// ============================ Overload resolution ============================
		{
			// Each candidate is better for a different argument, so none of them wins.
			checkForErrorOnCompileModule(
				R"( fun g(a: i32, b: i64) -> i64 = 1;
				fun g(a: i64, b: i32) -> i64 = 2;
				fun main() -> i32 = g(1i32, 1i32);
			)",
				{ "Call failed due to ambiguous overload resolution",
				  "Found coercible candidate",
				  "Found coercible candidate" },
				1
			);
		}
	}

	/**
	 * Errors of the `?T` interface on a non-trivially-copyable value type.
	 */
	void testOptionalErrors() {
		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun main() -> i32 = {
				var o: ?L = L(1i32);
				var b: L = o.value();
				return 0i32;
			} )",
			{ "Cannot implicitly copy a value of non-trivially-copyable type `L` out of "
			  "`ref mut L`" },
			1
		);

		checkForErrorOnCompileModule(
			R"( class L { v: i32; L.copy(o: ref L) = { return L(o.v); } }
			fun main() -> i32 = {
				var o: ?L = L(1i32);
				var b = o.valueOr(L(2i32));
				return 0i32;
			} )",
			{ "Call failed because none of the candidates accepts the given arguments",
			  "Cannot implicitly copy a value of non-trivially-copyable type `?L`",
			  "The given argument type `L` cannot be converted to the expected type `ref L`" },
			1
		);
	}

	/**
	 * Test error logging related to errors in expanded statements or inside the expanded code.
	 */
	void testErrorLoggingExpandStatements() {
		// ======= PARSE ERRORS IN EXPAND STATEMENTS =======
		checkForErrorOnCompileModule(
			R"(
				expand "fun foo";
			)",
			{ "Code expanded from here." },
			1
		);

		// Here we check for the parse error msg and two `expanded from` notes.
		checkForErrorOnCompileModule(
			R"(
				expand " expand \" fun a \"  ";
			)",
			{ "Expected the opening bracket `(` of the parameter list.",
			  "Code expanded from here.",
			  "Code expanded from here." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				expand " namespace N { fun a }  ";
			)",
			{ "Code expanded from here." },
			1
		);

		// An empty statement parses fine, but leaves nothing to expand.
		checkForErrorOnCompileModule(
			R"(
				expand ";";
			)",
			{ "contains no statement to expand" },
			1
		);

		// So does an empty string.
		checkForErrorOnCompileModule(
			R"(
				expand "";
			)",
			{ "contains no statement to expand" },
			1
		);


		// ======= ERRORS RELATED TO EXPANDED CODE =======

		checkForErrorOnCompileModule(
			R"(
				expand "fun bar() = 10;";
				expand "fun bar(x: i64 = 0) = 10;";

				fun main() -> i32 = {
					bar(); # ambiguous call, both overloads match
					return 0i32;
				}
			)",
			{},
			1
		);

		checkForErrorOnCompileModule(
			R"(
				expand "fun foo(x: i64) = 10 + y;"; # error: `y` is not defined
			)",
			{ "y", "not found" },
			1
		);

		// ======= ERRORS IN EXPANSION EXPRESSION =======

		checkForErrorOnCompileModule(
			R"(
				expand 1;
			)",
			{ "i64", "cannot be converted to any of the accepted types", "str", "String" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				expand y;
			)",
			{ "y", "not found" },
			1
		);

		// ======= ERRORS IN EXPANDED CODE DOES NOT PREVENT OTHER DIAGNOSTICS =======

		checkForErrorOnCompileModule(
			R"(
				expand "fun foo(x: i64) -> i64 = 10 + y;";

				fun bar() = {
					return foo(1, 1);
				}

			)",
			{},
			2
		);

		checkForErrorOnCompileModule(
			R"(	
				namespace N { expand y; }

				fun foo() = z;
			)",
			{ "y", "z", "not found" },
			2
		);

		checkForErrorOnCompileModule(
			R"(
				class T {
					x: i64 = 1;

					fun m1() = {
						expand "return y";
					}

					fun m2() = {
						expand "return z";
					}
				}

				fun main() = {
					return w;
				}

			)",
			{ "not found" },
			3  // The order of the errors is not deterministic, so we just check the count here.
		);
		// Here I test two things, one if the `code expanded from here`
		// is generated and second if the error position is correct,
		// the position of the `exact candidate` should be the position of the 'expand'.
		checkForErrorOnCompileModule(
			R"(
				const str_a = "expand \"fun foo() -> i64 = 1 + 1;\"; ";
				const str_b = "fun foo() -> f64 = 1.0 + 1.0;";
				namespace N {
					expand str_a;
					expand str_b;
				}

				fun foo() = N.foo();
			)",
			{
				"Call failed",
				"Found exact candidate.",
				".dk:5:6",
				"Code expanded from here.",
				".dk:5:6",
				"Code expanded from here.",
				".dk:5:6",
				"Found exact candidate.",
				".dk:6:6",
				"Code expanded from here.",
				".dk:6:6",
			},
			1
		);
	}

	/**
	 * Test error logging related to errors on cyclic compilation.
	 */
	void testErrorLoggingCyclicErrors() {
		checkForErrorOnCompileModule(
			R"(
				const a = b;
				const b = a;
			)",
			{ "cycle" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun foo() = {
					return bar();
				}

				fun bar() = {
					return foo();
				}
			)",
			{ "cycle" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				const X = xWithAdded(10);
				fun xWithAdded(v: i64) = X + v;
			)",
			{ "cycle" },
			1
		);
	}

	void testErrorLoggingTemplates() {
		// @TODO: #3042 adjust the tests here

		// ============================ Errors inside template ============================

		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				fun foo() = {
					return a + b;
				}

				fun main() = {
					foo[1]();
				}
			)",
			{ "Symbol 'b' not found in lookup" },
			1
		);

		// The caller does not depend on the instantiation's body (the return type is explicit), so
		// only the replicated instantiation fails. The module must fail, not panic.
		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				fun foo() -> i64 = {
					return a + b;
				}

				fun main() -> i32 = foo[1]() as i32;
			)",
			{ "Symbol 'b' not found in lookup" },
			1
		);

		// The same for replicated global data of an instantiation.
		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				namespace N {
					const c: i64 = a + b;
				}

				fun main() -> i32 = N[1].c as i32;
			)",
			{ "Symbol 'b' not found in lookup" },
			1
		);

		// ============================ Errors inside arguments ============================

		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				namespace N { }

				fun main() -> i32 = {
					N[1, 2, 3];
					return 0i32;
				}

			)",
			{ "argument count", "parameter count" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				namespace N { }

				fun main() -> i32 = {
					N[i64];
					return 0i32;
				}

			)",
			{ "cannot be converted to type" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				namespace N { }

				fun main() -> i32 = {
					N[a];
					return 0i32;
				}

			)",
			{ "not found" },
			1
		);

		// ============================ Square call on a non-template ============================

		// `[]` on a value that is not a template is an index, not a bake.
		checkForErrorOnCompileModule(
			R"(
				const a = 1;

				fun main() -> i32 = {
					a[1];
					return 0i32;
				}

			)",
			{ "Index operator base must be indexable." },
			1
		);

		// ============================ Bad template usage ============================

		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				namespace Number { }

				fun main() -> i32 = {
					return Number;  # bare template use
				}

			)",
			{ "cannot be converted to type `i32`" },
			1
		);


		checkForErrorOnCompileModule(
			R"(
				template(a: i64)
				namespace N { }

				fun main() -> i32 = {
					N[a = 1];
					return 0i32;
				}

			)",
			{ "Feature not implemented" },
			1
		);
	}

	/// @brief Template arguments of a called function template that cannot be deduced, and
	/// `refkind` applied to something other than a `typeoperator`.
	void testTemplateArgumentDeductionErrors() {
		checkForErrorOnCompileModule(
			R"(
				template(T: type)
				fun make() -> i64 = 0;

				fun main() -> i32 = make();
			)",
			{ "Cannot deduce the template parameter `T` of `make` from the arguments of the "
			  "call." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(A: type, B: type)
				fun second(a: A) -> A = a;

				fun main() -> i32 = second(1i64);
			)",
			{ "Cannot deduce the template parameter `B` of `second` from the arguments of the "
			  "call." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(n: i64)
				fun times(x: i64) -> i64 = x * n;

				fun main() -> i32 = times(2i64);
			)",
			{ "Cannot deduce the template parameter `n` of `times`, because it is not a type." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(T: type)
				fun f(x: if T != i32 then T else bool) -> i64 = 0;

				fun main() -> i32 = f(1i32);
			)",
			{ "The type of the parameter `x` of `f` changes when the deduced template arguments "
			  "are "
			  "put in it, so they cannot be deduced from it." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(T: type)
				fun ident(x: T) -> T = x;

				fun main() -> i32 = ident(undefined_thing);
			)",
			{ "Symbol 'undefined_thing' not found in lookup" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(refkind: type)
				fun f(x: refkind i64) -> i64 = 0;

				fun main() -> i32 = f[i64](1);
			)",
			{ "`refkind` must be a `typeoperator`." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun f(refkind: i64) -> i64 = {
					var x: refkind i64 = 0;
					return x;
				}

				fun main() -> i32 = f(1) as i32;
			)",
			{ "`refkind` must be a constant." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun f(x: refkind i64) -> i64 = 0;

				fun main() -> i32 = f(1) as i32;
			)",
			{ "Symbol 'refkind' not found in lookup" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(refkind: typeoperator)
				fun f(v: str | refkind i64) -> i64 = 0;

				fun main() -> i32 = f("lit");
			)",
			{ "Cannot deduce the template parameter `refkind` of `f` from the arguments of the "
			  "call." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(T: type)
				class A { v: T; }

				template(T: type)
				class B { v: T; }

				template(T: type)
				fun f(x: A[T]) -> i64 = 0;

				fun main() -> i32 = {
					var b: B[i64];
					return f(b);
				}
			)",
			{ "Cannot deduce the template parameter `T` of `f` from the arguments of the call." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(T: type, U: type)
				fun f(x: T | U) -> i64 = 0;

				fun main() -> i32 = {
					var a: i32 | i64 = 0i32;
					return f(a);
				}
			)",
			{ "The arguments of the call allow more than one value of the template parameter `T` "
			  "of `f`." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(T1: type, T2: type, T3: type, T4: type, T5: type)
				fun f(x: T1 | T2 | T3 | T4 | T5) -> i64 = 0;

				fun main() -> i32 = {
					var a: i8 | u8 | i16 | u16 | i32 = 0i32;
					return f(a);
				}
			)",
			{ "There are too many ways to match the arguments of the call with the parameters of "
			  "`f` to deduce its template parameters." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				template(T: type, refkind2: typeoperator)
				fun f(x: refkind2 T) -> i64 = 0;

				fun main() -> i32 = f(1) as i32;
			)",
			{ "`T` is used as an operator here, but it is not an operator." },
			1
		);
	}

	/// @brief `move` only accepts values that own themselves, i.e. locals and temporaries.
	void testMoveOperandErrors() {
		const std::string_view msg = "`move` can only be applied to an owned local variable.";

		// A field is a projection of a value the class owns, so it cannot be moved out of on its
		// own.
		checkForErrorOnCompileModule(
			R"(
				class Cls { x: i64; }
				fun moveField() = {
					let a = Cls(10);
					move a.x;
				}
			)",
			{ msg },
			1
		);

		// The same for an element of an array.
		checkForErrorOnCompileModule(
			R"(
				fun moveElement() = {
					var arr: i64[2];
					move arr[0];
				}
			)",
			{ msg },
			1
		);

		// A global is not owned by the moving scope.
		checkForErrorOnCompileModule(
			R"(
				var g: i64 = 5;
				fun moveGlobal() = {
					move g;
				}
			)",
			{ msg },
			1
		);
	}

	void testCopyMoveErrors() {
		checkForWarningOnCompileModule(
			R"(
				fun copyLocal() -> i64 = {
					let a: i64 = 5;
					let b = copy a;
					return b;
				}
			)",
			{ "Type `i64` is trivially copyable. No need to use the explicit `copy` "
			  "keyword." },
			1
		);

		// No warning.
		checkForWarningOnCompileModule(
			R"(
				fun copyRef(r: ref i64) -> i64 = copy r;
				fun copyBox(b: box i64) -> i64 = copy b;
			)",
			{},
			0
		);

		checkForErrorOnCompileModule(
			R"(
				class Res { x: i64; }
				fun moveTemporary() = {
					var a = move Res(1);
				}
			)",
			{ "A temporary is moved out of implicitly, `move` is not needed here." },
			1
		);
	}

	/// @brief `ptrof` rejects the same operands `&` rejects, and cannot be evaluated at comp time.
	void testPtrOfErrors() {
		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var p = ptrof 10;
				}
			)",
			{ "Tried to take a pointer to a temporary" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var u = ();
					var p = ptrof u;
				}
			)",
			{ "does not carry information" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				var g: i32 = 5i32;
				const A = ptrof g;
			)",
			{ "Expression cannot be evaluated at compile-time.",
			  "Using the variable `g` in a constant expression is invalid." },
			1
		);
	}

	void testPointerCastErrors() {
		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var x: i32 = 10i32;
					var p = x as ptr i32;
				}
			)",
			{ "Invalid cast from type", "i32", "ptr i32" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var x: i32 = 10i32;
					var r: ref i32 = &x;
					var m = r as manyptr i32;
				}
			)",
			{ "Invalid cast from type", "ref i32", "manyptr i32" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var b: box i32 = new 10i32;
					var m = b as manyptr i32;
				}
			)",
			{ "Invalid cast from type", "box i32", "manyptr i32" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var x: i32 = 10i32;
					var p: ptr i32 = &x as ptr i32;
					var m = p as manyptr i32;
				}
			)",
			{ "Invalid cast from type", "ptr i32", "manyptr i32" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var x: i32 = 10i32;
					var p: ptr i32 = &x as ptr i32;
					var q = p as ptr i64;
				}
			)",
			{ "Invalid cast from type", "ptr i32", "ptr i64" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var x: i32 = 10i32;
					var p = &x as ptr i64;
				}
			)",
			{ "Invalid cast from type", "ref mut i32", "ptr i64" },
			1
		);
		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var x: box i32 = new 10i32;
					var p = x as ptr i64;
				}
			)",
			{ "Invalid cast from type", "box i32", "ptr i64" },
			1
		);
		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var x = 10;
					var y = *x;
				}
			)",
			{ "Tried to dereference an invalid type" },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var a: i32 = 1i32;
					var r: ref i32 = &a;
					var r2: ref i64 = r;
				}
			)",
			{ "Type `ref i32` cannot be converted to type `ref i64`." },
			1
		);

		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var b: box i32 = new 1i32;
					var b2: box i64 = b;
				}
			)",
			{ "Type `box i32` cannot be converted to type `box i64`." },
			1
		);
	}

	/** @brief `%` on floating-point operands is reported, not lowered. */
	void testFloatRemainderError() {
		checkForErrorOnCompileModule(
			R"(
				fun main() = {
					var a: f64 = 7.5;
					var b = a % 2.0;
				}
			)",
			{ "Operator `%` is not supported for floating-point types yet." },
			1
		);
	}

	/**
	 * Test error reporting for expressions that are well-typed (so they pass HOUT creation)
	 * but fail later, during the compile-time evaluation itself.
	 */
	void testCompTimeEvaluationErrors() {
		const std::string_view div_by_zero
		    = "Division by zero in compile-time expression evaluation.";
		const std::string_view mod_by_zero
		    = "Modulo by zero in compile-time expression evaluation.";
		const std::string_view invalid_shift
		    = "Invalid shift amount in compile-time expression evaluation.";

		// ======================= Failing arithmetic in tree eval =======================
		{
			checkForErrorOnCompileModule(R"(const A: i64 = 1 / 0;)", { div_by_zero }, 1);
			checkForErrorOnCompileModule(R"(const A: i64 = 1 % 0;)", { mod_by_zero }, 1);
			checkForErrorOnCompileModule(R"(const A: i64 = -(1 / 0);)", { div_by_zero }, 1);

			checkForErrorOnCompileModule(R"(const A = 1 << 64;)", { invalid_shift }, 1);
			checkForErrorOnCompileModule(R"(const A = 1 << 100;)", { invalid_shift }, 1);
			checkForErrorOnCompileModule(R"(const A = 1 >> 64;)", { invalid_shift }, 1);
			checkForErrorOnCompileModule(R"(const A = 1 >> 65;)", { invalid_shift }, 1);

			checkForErrorOnCompileModule(R"(const A = 1 << (-1);)", { invalid_shift }, 1);
			checkForErrorOnCompileModule(R"(const A: i64 = 10 >> (-5);)", { invalid_shift }, 1);
		}

		// ======================= Failure propagation through sub-expressions =======================
		{
			// Parenthesis expression.
			checkForErrorOnCompileModule(R"(const A: i64 = (1 / 0);)", { div_by_zero }, 1);
			checkForErrorOnCompileModule(R"(const A = (1 << 64);)", { invalid_shift }, 1);

			// Tuple element. A tuple of values is evaluated by the VM, not by the tree evaluation,
			// so the shift follows the run-time semantics and reports no `invalid_shift` error.
			// @TODO: #3792 Check the arithmetic operations evaluated on the compile-time DVM.
			checkForErrorOnCompileModule(R"(const A = (1 << 64, 2);)", {}, 0, false);
			checkForErrorOnCompileModule(
				R"(const A = (1 / 0, 2);)",
				{ "Compile time evaluation of this expression failed", "Tried dividing by zero" },
				1
			);

			// Cast source expression.
			checkForErrorOnCompileModule(R"(const A = (1 / 0) as f64;)", { div_by_zero }, 1);
			checkForErrorOnCompileModule(R"(const A = (1 << 64) as f64;)", { invalid_shift }, 1);

			// Static array size.
			checkForErrorOnCompileModule(R"(const A = i64[1 / 0];)", { div_by_zero }, 1);
			checkForErrorOnCompileModule(R"(const A = i64[1 << 64];)", { invalid_shift }, 1);

			// Taken ternary branch (the untaken one is never evaluated).
			checkForErrorOnCompileModule(
				R"(const A: i64 = if true then 1 / 0 else 2;)", { div_by_zero }, 1
			);
			checkForErrorOnCompileModule(
				R"(const A = if true then 1 << 64 else 2;)", { invalid_shift }, 1
			);
		}

		// ======================= Failing comparison chains =======================
		{
			// The chain is well-typed, so it fails during evaluation and not on HOUT creation.
			// Chains are evaluated lazily, so the failure has to be in a comparison that is
			// actually reached.
			checkForErrorOnCompileModule(R"(const A: bool = 1 < 2 / 0 < 3;)", { div_by_zero }, 1);

			checkForErrorOnCompileModule(
				R"(const A: bool = if 1 < 2 / 0 < 3 then true else false;)", { div_by_zero }, 1
			);

			// A chain over a value that is only known at runtime.
			checkForErrorOnCompileModule(
				R"(
				fun main() -> i32 = {
					var x = 1;
					const c: bool = 0 < x < 3;
					return 0i32;
				}
			)",
				{ "Expression cannot be evaluated at compile-time." },
				1
			);
		}

		// ======================= Not-yet-implemented evaluations =======================
		{
			// A call that has to go through the DVM, but fails while being evaluated there.
			checkForErrorOnCompileModule(
				R"(
				fun f(x: i64) -> i64 = x / 0;
				const A: i64 = f(10);
			)",
				{ "Compile time evaluation of this function call failed or returned unsupported "
				  "result." },
				1
			);
		}
	}

	void testManglingErrors() {
		using namespace compiler::helios;
		constexpr char PRINTABLE     = '@';
		constexpr char NON_PRINTABLE = '\x07f';

		const auto [_, root_scope_prt] = test_utils::getModule(
			fs::File(path(
				base::strConcat("test_modules/error_generating/mod_w_prt_char_", PRINTABLE, "_")
			))
		);
		const auto id_prt = test_utils::getChain("foo", root_scope_prt).back();

		// note: `Delete` is not-printable on win/linux/mac but it's allowed in filenames
		ASSERT_TRUE(not std::isprint(static_cast<unsigned char>(NON_PRINTABLE)));
		const auto [dummy, root_scope_nprt] = test_utils::getModule(
			fs::File(path(
				base::strConcat(
					"test_modules/error_generating/mod_w_non_prt_char_", NON_PRINTABLE, "_"
				)
			))
		);
		std::ignore        = dummy;  // @todo: #4379 replace `dummy` with `_`
		const auto id_nprt = test_utils::getChain("foo", root_scope_nprt).back();

		query::utils::withContextDo([&](query::Context& ctx) {
			ctx.query<mangler::QueryMangledSymbol>({ .symbol_key = id_prt });
			checkForError(
				{ "[Feature not implemented] Name of a module contains a character that is not "
				  "allowed yet: '@' (int: 64)" },
				1
			);

			ctx.query<mangler::QueryMangledSymbol>({ .symbol_key = id_nprt });
			checkForError(
				{ "[Feature not implemented] Name of a module contains a character that is not "
				  "allowed yet: [not-printable] (int: 127)" },
				1
			);
		});
	}

	void testErrorBadExpr() {
		using namespace compiler::helios;

		auto [_, root_scope]
		    = test_utils::getModule(fs::File(path("test_modules/error_generating/bad_expr")));


		// Stuff in this fails on the HOUT creation level instead of during the evaluation.
		// `CHAIN_EVAL_FAILURE` below covers the failing compile-time evaluation of a chain.

		ASSERT_TRUE(
			query::entryPoint<QueryConstValueOf>(
				test_utils::getChain("InvalidExpr", root_scope).back()
			)
				.hasFailed()
		);

		try {
			test_utils::getConstValueAs<i64>("InvalidSym", root_scope);
			CORE_PANIC("Should throw.");
		} catch (query::internal::QueryFailedException& err) {
			// Since this branch was chosen, everything worked well.
		}

		try {
			test_utils::getConstValueAs<i64>("C", root_scope);
			CORE_PANIC("Should throw.");
		} catch (query::internal::QueryFailedException& err) {
			// Since this branch was chosen, everything worked well.
		}

		// This fails on the HOUT creation level instead of during the evaluation.
		try {
			test_utils::getConstValueAs<bool>("InvalidCompMiddle", root_scope);
			CORE_PANIC("Should throw.");
		} catch (query::internal::QueryFailedException& err) {
			// Since this branch was chosen, everything worked well.
		}

		try {
			test_utils::getConstValueAs<bool>("InvalidCompFirst", root_scope);
			CORE_PANIC("Should throw.");
		} catch (query::internal::QueryFailedException& err) {
			// Since this branch was chosen, everything worked well.
		}

		try {
			test_utils::getConstValueAs<f32>("INVALID_ADD", root_scope);
			CORE_PANIC("Should throw.");
		} catch (query::internal::QueryFailedException& err) {
			// Since this branch was chosen, everything worked well.
		}

		try {
			test_utils::getConstValueAs<bool>("CHAIN_MIXED_TYPES_TRUE", root_scope);
			CORE_PANIC("Should throw.");
		} catch (query::internal::QueryFailedException& err) {
			// Since this branch was chosen, everything worked well.
		}

		// Unlike the chains above, this one is well-typed, so it only fails during the
		// compile-time evaluation of the chain itself.
		try {
			test_utils::getConstValueAs<bool>("CHAIN_EVAL_FAILURE", root_scope);
			CORE_PANIC("Should throw.");
		} catch (query::internal::QueryFailedException& err) {
			// Since this branch was chosen, everything worked well.
		}
	}

	void testDiagnosticErrorsCorrectness() {
		using namespace helios::code;
		using namespace helios;
		using dia::testDiagnosticMessage;

		std::stringstream ss;

		testDiagnosticMessage<ControlFlowLeavesInitializerError>(
			ss, dia::StablePosition::fakePosition(), "return", "a default argument"
		);
		testDiagnosticMessage<DefaultArgumentUsesParameterError>(
			ss, dia::StablePosition::fakePosition(), "a"
		);

		for (const auto reason:
		     { templates::TemplateDeductionFailure::Reason::NonTypeParameter,
		       templates::TemplateDeductionFailure::Reason::Undeduced,
		       templates::TemplateDeductionFailure::Reason::Ambiguous,
		       templates::TemplateDeductionFailure::Reason::Overflow,
		       templates::TemplateDeductionFailure::Reason::ParameterTypeChanged })
			testDiagnosticMessage<TemplateArgumentDeductionFailedError>(
				ss, dia::StablePosition::fakePosition(), reason, "foo", "T"
			);

		query::utils::withContextDo([&](query::Context& ctx) {
			using enum tsh::IntegralAbstractType::Signedness;
			const auto int32_type
			    = tsh::getIntegralType(ctx, 32, tsh::IntegralAbstractType::Signedness::Signed);
			auto st = tsh::ValueType<>::direct(int32_type);

			// UndefinedBinaryOperatorError
			testDiagnosticMessage<UndefinedBinaryOperatorError>(
				ss,
				dia::StablePosition::fakePosition(),
				"+",
				makeBox<InteractiveType>(ctx, st),
				makeBox<InteractiveType>(ctx, st)
			);

			// UndefinedUnaryOperatorError
			testDiagnosticMessage<UndefinedUnaryOperatorError>(
				ss, dia::StablePosition::fakePosition(), "-", makeBox<InteractiveType>(ctx, st)
			);

			// InvalidNumericLiteralError
			testDiagnosticMessage<InvalidNumericLiteralError>(
				ss, dia::StablePosition::fakePosition()
			);

			// NumericLiteralTooLargeError
			testDiagnosticMessage<NumericLiteralTooLargeError>(
				ss, dia::StablePosition::fakePosition()
			);

			// LiteralDoesNotFitError
			testDiagnosticMessage<LiteralDoesNotFitError>(
				ss, dia::StablePosition::fakePosition(), "signed integer"
			);

			// KeywordNotAValueError
			testDiagnosticMessage<KeywordNotAValueError>(
				ss, dia::StablePosition::fakePosition(), lang_def::Keyword::Fun
			);

			// SingleStmtFunctionMustBeExprError
			testDiagnosticMessage<SingleStmtFunctionMustBeExprError>(
				ss, dia::StablePosition::fakePosition()
			);

			// ImmutableVariableNoInitError
			testDiagnosticMessage<ImmutableVariableNoInitError>(
				ss, dia::StablePosition::fakePosition()
			);

			// ConstWithoutValueError
			testDiagnosticMessage<ConstWithoutValueError>(ss, dia::StablePosition::fakePosition());
		});
	}

	/**
	 * An `InteractiveType` made from the PST of a type expression names the type the way the
	 * user wrote it, here the `using ... as` alias `Q`, and not the class it resolves to.
	 */
	void testInteractiveTypeKeepsWrittenAliasName() {
		using namespace helios;
		using namespace helios::code;

		auto module_id = frontend::createModuleTreeFromContents(R"(
			namespace N {
				class Point { x: i64; }
			}
			using N.Point as P;
			using P as Q;
			var v: Q;
		)");
		auto scope     = test_utils::getModuleScope(module_id);
		auto v_sym     = test_utils::getChain("v", scope).back();
		auto v_type    = test_utils::getValueTypeOf("v", scope);

		std::stringstream written;
		std::stringstream resolved;
		query::utils::withContextDo([&](query::Context& ctx) {
			auto variable = maybeSymbolPst(v_sym).value().unlock(ctx).dynamicCast<pst::Variable>();
			assertTrue(variable.has_value(), "Expected `v` to be declared by a variable.");
			auto type_expr = variable.value()->getType().value().unlock(ctx)->getExpr().unlock(ctx);

			dia::testDiagnosticMessage<UndefinedUnaryOperatorError>(
				written,
				dia::StablePosition::fakePosition(),
				"-",
				makeBox<InteractiveType>(ctx, v_type, type_expr)
			);
			dia::testDiagnosticMessage<UndefinedUnaryOperatorError>(
				resolved,
				dia::StablePosition::fakePosition(),
				"-",
				makeBox<InteractiveType>(ctx, v_type)
			);
		});

		assertTrue(
			written.str().contains("for type `Q`"),
			"Expected the written alias name `Q`:\n" + written.str()
		);
		assertTrue(
			!resolved.str().contains("for type `Q`"),
			"Expected the resolved type without a PST expression:\n" + resolved.str()
		);
	}

	void testUnsupportedAccessErrors() {
		// Drop what the earlier tests left in the logger, so each case counts only its own error.
		query::Context::dumpToOneLoggerAndClear();

		// `.?` and `::` parse like `.`, but only `.` is compiled for now.
		checkForErrorOnCompileModule(
			"namespace N { const a: i64 = 1; } const A: i64 = N.?a;",
			{ "Feature not implemented", "The `.?` access operator is not supported yet." },
			1
		);
		checkForErrorOnCompileModule(
			"namespace N { const a: i64 = 1; } const A: i64 = N::a;",
			{ "Feature not implemented", "The `::` access operator is not supported yet." },
			1
		);
	}

	void testDuplicatedDefinitions() {
		// Duplicated function.
		checkForErrorOnCompileModule(
			R"(
                fun a() -> i64 = { return 1; }
                fun a() -> i64 = { return 2; }
            )",
			{ "Symbol 'a' is already defined.", "Previous declaration here." },
			1
		);

		// Duplicated class.
		checkForErrorOnCompileModule(
			R"(
                class T { x: i64 = 0; }
                class T { x: i64 = 0; }
            )",
			{ "Symbol 'T' is already defined.", "Previous declaration here." },
			1
		);

		// Duplicated global variable.
		checkForErrorOnCompileModule(
			R"(
                var a: i64 = 123;
                var a: i64 = 12;
            )",
			{ "Symbol 'a' is already defined.", "Previous declaration here." },
			1
		);

		// Duplicated class field.
		checkForErrorOnCompileModule(
			R"(
                class T {
                    y: i64 = 0;
                    y: i64 = 0;
                }
            )",
			{ "Symbol 'y' is already defined.", "Previous declaration here." },
			1
		);

		// Every redefinition of a field is reported, not only the first one.
		checkForErrorOnCompileModule(
			R"(
                class T {
                    y: i64 = 0;
                    y: i64 = 0;
                    x: i64 = 0;
                    x: i64 = 0;
                }
            )",
			{ "Symbol 'y' is already defined.", "Symbol 'x' is already defined." },
			2
		);

		// Duplicated destructor.
		checkForErrorOnCompileModule(
			R"(
                class D {
                    v: i64 = 1;
                    D.destroy() = { }
                    D.destroy() = { }
                }
                fun main() -> i32 = {
                    var d = D();
                    return 0i32;
                }
            )",
			{ "Symbol 'destroy' is already defined.", "Previous declaration here." },
			1
		);

		// Every duplicated special member is reported, not only the first one.
		checkForErrorOnCompileModule(
			R"(
                class D {
                    v: i64 = 1;
                    D.copy(other: ref D) = { }
                    D.copy(other: ref D) = { }
                    fun toString() -> String = "a";
                    fun toString() -> String = "b";
                }
                fun main() -> i32 = {
                    var d = D();
                    return 0i32;
                }
            )",
			{ "Symbol 'copy' is already defined.", "Symbol 'toString' is already defined." },
			2
		);
	}

	/**
	 * @brief Tests the argument checks of `@c_symbol_name("<name>")`: it takes exactly one string
	 * literal, which must be a valid C identifier, and only goes on a `fundecl`.
	 */
	void testCSymbolNameAttributeErrors() {
		constexpr std::string_view EXPECTS_ONE_STRING
		    = "Attribute 'c_symbol_name' expects exactly one string literal argument.";

		checkForErrorOnCompileModule(
			R"(extern("C") { @c_symbol_name fundecl f(a: i64) -> i64; })", { EXPECTS_ONE_STRING }, 1
		);
		checkForErrorOnCompileModule(
			R"(extern("C") { @c_symbol_name() fundecl f(a: i64) -> i64; })",
			{ EXPECTS_ONE_STRING },
			1
		);
		checkForErrorOnCompileModule(
			R"(extern("C") { @c_symbol_name("a", "b") fundecl f(a: i64) -> i64; })",
			{ EXPECTS_ONE_STRING },
			1
		);
		checkForErrorOnCompileModule(
			R"(extern("C") { @c_symbol_name(1) fundecl f(a: i64) -> i64; })",
			{ EXPECTS_ONE_STRING },
			1
		);

		for (std::string_view bad_name: { "", "1abc", "a-b", "a b" }) {
			auto module = base::strConcat(
				R"(extern("C") { @c_symbol_name(")", bad_name, R"(") fundecl f(a: i64) -> i64; })"
			);
			auto message = base::strConcat(
				"Attribute 'c_symbol_name' expects a valid C identifier, got '", bad_name, "'."
			);
			checkForErrorOnCompileModule(module, { message }, 1);
		}

		checkForErrorOnCompileModule(
			R"(@c_symbol_name("f") fun f() -> i64 = 0;)",
			{ "Attribute is not supported on this type of statement" },
			1
		);
	}

	void testBackendDependentAttributeErrors() {
		// ==================== Attribute format errors ====================

		checkForErrorOnCompileModule(
			R"(@unknown_attr fun a() -> i64 = 0;)", { "is not recognized" }, 1
		);

		checkForErrorOnCompileModule(
			R"(@foo.bar fun a() -> i64 = 0;)", { "Attribute is not supported" }, 1
		);

		// @backend_dependent on `fun` instead of `fundecl`
		checkForErrorOnCompileModule(
			R"(@backend_dependent fun a() -> i64 = 0;)",
			{ "Attribute is not supported on this type of statement" },
			1
		);

		// Mutually exclusive @dvm_only_impl and @native_only_impl on same function
		// (also triggers missing @backend_dependent fundecl, so 2 errors total)
		checkForErrorOnCompileModule(
			R"(@dvm_only_impl @native_only_impl fun func() -> i64 = { return 10; })",
			{ "exclusive" },
			2
		);

		// ==================== Missing counterpart errors ====================

		// @backend_dependent fundecl with no @dvm_only_impl implementation
		checkForErrorOnCompileModule(
			R"(
                @backend_dependent
                fundecl func() -> i64;

                @native_only_impl
                fun func() -> i64 = { return 20; }
            )",
			{ "dvm_only_impl" },
			1
		);

		// @dvm_only_impl with no corresponding @backend_dependent fundecl
		checkForErrorOnCompileModule(
			R"(
                @dvm_only_impl
                fun func() -> i64 = { return 10; }
            )",
			{ "backend_dependent" },
			1
		);

		// ==================== Signature mismatch errors ====================

		// Return type mismatch between fundecl and dvm impl
		checkForErrorOnCompileModule(
			R"(
                @backend_dependent
                fundecl func() -> i64;

                @dvm_only_impl
                fun func() -> f64 = { return 10.0; }

                @native_only_impl
                fun func() -> i64 = { return 20; }
            )",
			{ "does not match" },
			1
		);

		// Parameter type mismatch between fundecl and dvm impl
		checkForErrorOnCompileModule(
			R"(
                @backend_dependent
                fundecl func(x: i32) -> i64;

                @dvm_only_impl
                fun func(x: i64) -> i64 = { return 0; }

                @native_only_impl
                fun func(x: i32) -> i64 = { return x; }
            )",
			{ "does not match" },
			1
		);

		// Parameter name mismatch between fundecl and dvm impl
		checkForErrorOnCompileModule(
			R"(
                @backend_dependent
                fundecl func(x: i32) -> i64;

                @dvm_only_impl
                fun func(y: i32) -> i64 = { return y; }

                @native_only_impl
                fun func(x: i32) -> i64 = { return x; }
            )",
			{ "does not match" },
			1
		);

		// ==================== Initial value errors ====================

		// @dvm_only_impl with a parameter that has a default value
		checkForErrorOnCompileModule(
			R"(
                @backend_dependent
                fundecl func(x: i64) -> i64;

                @dvm_only_impl
                fun func(x: i64 = 5) -> i64 = { return x; }

                @native_only_impl
                fun func(x: i64) -> i64 = { return x; }
            )",
			{ "Initial value is not allowed here" },
			1
		);
	}

	/**
	 * A syntax error can leave a null PST element. The PST already reports the error, so
	 * HELIOS should only fail, without logging a `PST Accessed a nullptr` error: the only
	 * messages are the two parse errors, one per function.
	 */
	void testNullElementsAfterSyntaxErrors() {
		for (const auto& [statement, parse_error]:
		     std::vector<std::pair<std::string_view, std::string_view>>{
				 { "let y = (,);", "Expected an expression here" },
				 { "let y = f(x = );", "Expected an expression here" },
				 { "let y = f( + );", "Expression has only prefix operators." },
				 { "if (true) ;", "Statement expected." },
			 }) {
			checkForErrorOnCompileModule(
				base::strConcat(
					"fun f(x: i64) -> i64 = { return x; }\n",
					"fun g() -> i64 = { ",
					statement,
					" return 0; }\n",
					"fun h() = { ",
					statement,
					" return 0; }\n"
				),
				{ parse_error, parse_error },
				2
			);
		}
	}

	/**
	 * A parse error must fail the module even when the parser recovers and every remaining
	 * statement compiles. The diagnostic itself lives in the PST logger, not in the query context.
	 */
	void testParseErrorsFailModule() {
		checkForErrorOnCompileModule(
			"fun main() -> i32 = { return 0i32; }\nimport",
			{ "This selector list shouldn't be empty." },
			1
		);
	}

	/**
	 * Errors of `using` and `import` statements:
	 * - forms that already parse but are not compiled yet say so, instead of silently compiling
	 *   only a part of the statement;
	 * - a name brought in by a wildcard cannot start the path of another selector;
	 * - an `import` the parser kept no selector for (missing `;`) logs nothing more;
	 * - a `using`/`import` that points at nothing is reported even when no name is looked up
	 *   through it, and an `import` inside a function is reported as misplaced and resolved too.
	 */
	void testUsingImportErrors() {
		query::Context::dumpToOneLoggerAndClear();

		constexpr std::string_view NAMESPACE = R"(
			namespace N {
				const a = 1;
				const b = 2;
			}
		)";

		const std::vector<std::pair<std::string_view, std::string_view>> cases = {
			{ "using N.* hides a;", "`hides` in `using` is not supported yet." },
			{ "using N.* hides {a, b};", "`hides` in `using` is not supported yet." },
			{ "using N.{a};", "A nested selector list in `using` is not supported yet." },
			{ "using N.a, N.b;", "More than one selector in `using` is not supported yet." },
			{ "import N.* hides a;", "`hides` in `import` is not supported yet." },
			{ "import N.{a, b};", "A nested selector list in `import` is not supported yet." },
			{ "import N.a, N.b;", "More than one selector in `import` is not supported yet." },
		};

		for (const auto& [statement, message]: cases)
			checkForErrorOnCompileModule(
				base::strConcat(NAMESPACE, statement), { message }, 1, false
			);

		checkForErrorOnCompileModule(
			R"(
				namespace N {
					namespace M {
						const C: i64 = 7;
					}
				}

				using N.*;

				# `M` is in scope here, so ordinary code may name it.
				const DIRECT: i64 = M.C;

				# ...but the path of a selector may not, so this one cannot be resolved.
				using M.C;

				const VIA_USING: i64 = C;
			)",
			{ "Symbol 'M' not found in lookup" },
			1
		);

		checkForErrorOnCompileModule(
			"import exp exp.io.*;\nfun main() -> i32 = 0i32;", { "Unexpected selector" }, 1
		);

		checkForErrorOnCompileModule(
			"import nonexistent;\nfun main() -> i32 = 0i32;", { "Module not found." }, 1
		);
		checkForErrorOnCompileModule(
			"import nonexistent.*;\nfun main() -> i32 = 0i32;", { "Module not found." }, 1
		);
		checkForErrorOnCompileModule(
			"namespace N { import missing; }\nfun main() -> i32 = 0i32;", { "Module not found." }, 1
		);
		checkForErrorOnCompileModule(
			"import nonexistent;\nimport nonexistent2;\nfun main() -> i32 = 0i32;",
			{ "Module not found.", "Module not found." },
			2
		);
		checkForErrorOnCompileModule(
			"fun main() -> i32 = { import nonexistent; return 0i32; }",
			{ /*"Module not found.",*/ "`import` statements are not allowed inside a function." },
			2
		);

		checkForErrorOnCompileModule(
			"using missing.a;\nfun main() -> i32 = 0i32;", { "missing" }, 1
		);
		checkForErrorOnCompileModule(
			"namespace N {}\nusing N.missing;\nfun main() -> i32 = 0i32;", { "missing" }, 1
		);
		checkForErrorOnCompileModule(
			"fun main() -> i32 = { using missing.*; return 0i32; }", { "missing" }, 1
		);
	}

	void testNameUsedAsOperator() {
		// `b` stands where an operator is expected, but it is a variable.
		checkForErrorOnCompileModule(
			"fun main() -> i32 = { var a = 1; var b = 2; var c = a b; return 0i32; }",
			{ "`b` is used as an operator here, but it is not an operator." },
			1
		);

		// A field of the left operand's type is not an operator method either.
		checkForErrorOnCompileModule(
			"class T { var A: i64; }\n"
			"fun main() -> i32 = { var x = T(1); var y = T(2); var r = x A y; return 0i32; }",
			{ "`A` is used as an operator here, but it is not an operator." },
			1
		);

		// The scope lookup finds a variable and an `infix` function of the same name.
		checkForErrorOnCompileModule(
			"class T { var v: i64; }\n"
			"fun infix A(a: T, b: T) -> i64 = a.v + b.v;\n"
			"fun main() -> i32 = {\n"
			"  var A = 1; var x = T(1); var y = T(2); var r = x A y; return r;\n"
			"}",
			{ "`A` names both a function and something that is not a function here" },
			1
		);

		// A variable in scope and an `infix` method of the left operand's type, of the same name.
		checkForErrorOnCompileModule(
			"class T {\n"
			"  var v: i64;\n"
			"  fun infix A(other: T) -> i64 = self.v + other.v;\n"
			"}\n"
			"fun main() -> i32 = {\n"
			"  var A = 1; var x = T(1); var y = T(2); var r = x A y; return r;\n"
			"}",
			{ "`A` names both a function and something that is not a function here" },
			1
		);

		// A field of the left operand's type and an `infix` function of the same name.
		checkForErrorOnCompileModule(
			"class T { var A: i64; }\n"
			"fun infix A(a: T, b: T) -> i64 = a.A + b.A;\n"
			"fun main() -> i32 = { var x = T(1); var y = T(2); var r = x A y; return r; }",
			{ "`A` names both a function and something that is not a function here" },
			1
		);

		// A function template cannot be used as an operator without instantiating.
		checkForErrorOnCompileModule(
			"template(T: type)\n"
			"fun infix A(a: T, b: T) -> T = a;\n"
			"fun main() -> i32 = { var r = 1 A 2; return r; }",
			{ "`A` is a template, it cannot be used as an operator without instantiating." },
			1
		);

		// A function template next to a plain overload of the same name.
		checkForErrorOnCompileModule(
			"template(T: type)\n"
			"fun infix A(a: T, b: T) -> T = a;\n"
			"fun infix A(a: i64, b: i64) -> i64 = a;\n"
			"fun main() -> i32 = { var r = 1 A 2; return r; }",
			{ "`A` names both a function and something that is not a function here" },
			1
		);
	}

	void testNameUsedAsUnaryOperator() {
		// `MOD` stands after the operand, where a suffix operator is expected.
		checkForErrorOnCompileModule(
			"fun main() -> i32 = { var MOD = 2; var res = 1; res MOD; return 0i32; }",
			{ "`MOD` is used as an operator here, but it is not an operator." },
			1
		);

		// A field of the operand's type is not an operator method either.
		checkForErrorOnCompileModule(
			"class T { var A: i64; }\n"
			"fun main() -> i32 = { var x = T(1); x A; return 0i32; }",
			{ "`A` is used as an operator here, but it is not an operator." },
			1
		);

		// A variable in scope and a function of the same name.
		checkForErrorOnCompileModule(
			"fun A(a: i64) -> i64 = a;\n"
			"fun main() -> i32 = { var A = 2; var res = 1; res A; return 0i32; }",
			{ "`A` names both a function and something that is not a function here" },
			1
		);

		// A variable in scope and a method of the operand's type, of the same name.
		checkForErrorOnCompileModule(
			"class T {\n"
			"  var v: i64;\n"
			"  fun A() -> i64 = self.v;\n"
			"}\n"
			"fun main() -> i32 = { var A = 2; var x = T(1); x A; return 0i32; }",
			{ "`A` names both a function and something that is not a function here" },
			1
		);

		// A function template cannot be used as an operator without instantiating.
		checkForErrorOnCompileModule(
			"template(T: type)\n"
			"fun A(a: T) -> T = a;\n"
			"fun main() -> i32 = { var res = 1; res A; return 0i32; }",
			{ "`A` is a template, it cannot be used as an operator without instantiating." },
			1
		);
	}

	void testStatementsOutsideFunctions() {
		checkForErrorOnCompileModule(
			"var g: i64 = 1;\n"
			"fun f() -> i64 = 1;\n"
			"1 + 2;"
			"\nfun main() -> i32 = { return f() as i32; }\n",
			{ "Only declarations are allowed at module level." },
			1
		);
	}

	void testExpressionsOutsideFunctions() {
		checkForErrorOnCompileModule(
			"fun f() -> i32 | f32 = 5i32;\n"
			"match (f()) { case x: i32 = 1; case _ = 0; };\n"
			"fun main() -> i32 = 0i32;\n",
			{ "Only declarations are allowed at module level." },
			1
		);
	}

	void testDeclarationsInsideFunctions() {
		const std::vector<std::pair<std::string_view, std::string_view>> cases = {
			{ "class Z { v: i64 = 0; }",
			  "Classes declared inside a function are not supported yet." },
			{ "namespace N { const a = 1; }",
			  "Namespaces declared inside a function are not supported yet." },
			{ "template(T: type) fun g(x: T) -> T = x;",
			  "Templates declared inside a function are not supported yet." },
			{ "export { const a = 1; }",
			  "`export` blocks are not allowed inside a function. Only module-level declarations "
			  "can be exported." },
			{ "debug { const a = 1; }",
			  "Specifier blocks inside a function are not supported yet." },
		};

		for (const auto& [declaration, message]: cases)
			checkForErrorOnCompileModule(
				base::strConcat("fun main() -> i32 = { ", declaration, " return 0i32; }"),
				{ message },
				1
			);
	}
};

TESTER_COMMON_MAIN("/src/compiler/core/helios/tests/")
