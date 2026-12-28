// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file lir_errors_test.cpp
 * @brief Errors that are only found while lowering to LIR. Such an error must make LIR lowering
 * fail after it was logged, not panic.
 */

#include <frontend/module_tree/module_tree.hpp>
#include <helios/queries/queries.hpp>
#include <helios/test_utils/helios_test_utils.hpp>
#include <lir/lir_lowering/lir_unit.hpp>
#include <mir/mir_lowering/mir_unit.hpp>

#include <base/except/exceptions.hpp>

#include <diagnostic/logger.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/entry/with_context_do.hpp>
#include <tester/tester.hpp>

#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace compiler;

namespace {
	/**
	 * @brief Lowers a module with the content @p module_content to LIR and checks that it parses,
	 * HELIOS and MIR succeed, LIR lowering fails, and exactly @p logged_msg_count messages
	 * containing every phrase of @p present_phrases were logged.
	 */
	void checkForErrorOnLIRLowering(
		std::string_view                     module_content,
		const std::vector<std::string_view>& present_phrases,
		u64                                  logged_msg_count
	) {
		frontend::ModuleID module_id
		    = frontend::createModuleTreeFromContents(module_content, "test_package");

		query::utils::withContextDo([&](query::Context& ctx) {
			auto hout_result = ctx.query<helios::QueryTopLevelEntities>(module_id);
			helios::test_utils::assertModuleTreeParses(ctx, module_id);
			CORE_ASSERT(hout_result->hasValue(), "Expected HELIOS to succeed.");
			auto logger = query::Context::dumpToOneLoggerAndClear();
			CORE_ASSERT(!logger->hasErrors(), "Expected no errors to be logged by HELIOS.");

			auto mir_result = mir::lowerToMIRUnit(ctx, &hout_result->valueOrPanic());
			CORE_ASSERT(mir_result.hasValue(), "Expected MIR lowering to succeed.");
			logger = query::Context::dumpToOneLoggerAndClear();
			CORE_ASSERT(!logger->hasErrors(), "Expected no errors to be logged by MIR.");

			auto lir_result = lir::lowerToLIRUnit(ctx, mir_result.valueOrPanic());
			CORE_ASSERT(lir_result.hasFailed(), "Expected LIR lowering to fail.");
			logger = query::Context::dumpToOneLoggerAndClear();

			std::stringstream logged_messages;
			logger->terminalPrint(logged_messages);
			std::cerr << "Logged messages:\n" << logged_messages.str() << "\n";
			CORE_ASSERT(
				logger->messageCount(),
				logged_msg_count,
				"Expected " + std::to_string(logged_msg_count) + " logged messages, got "
			        + std::to_string(logger->messageCount())
			);
			for (const auto& phrase: present_phrases) {
				CORE_ASSERT(
					logged_messages.str().find(phrase) != std::string::npos,
					"Expected logged messages to contain phrase: " + std::string(phrase)
				);
			}
		});
	}
}

class LIRErrorsTest final: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS LIRErrorsTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(cptrToNonExternCClassLocal);
		TESTER_ADD_TEST(cptrToNonExternCClassGlobal);
		TESTER_ADD_TEST(variadicParameterNotPromoted);
		TESTER_ADD_TEST(variantInCSignature);
		TESTER_ADD_TEST(variantCReturnType);
		TESTER_ADD_TEST(severalInvalidCSignatureTypes);
	}

private:
	/**
	 * @brief A `cptr` to a class that is not `extern("C")` has no layout, so the layout of a
	 * parameter of that type fails.
	 */
	void cptrToNonExternCClassLocal() {
		checkForErrorOnLIRLowering(
			R"(class Win { o: u8; }
               fun take(w: cptr Win) -> i64 = 0;)",
			{ "Invalid cptr type.", "nested non-extern(\"C\") class" },
			1
		);
	}

	/**
	 * @brief The same layout error on the type of a global, whose layout is read outside of any
	 * LIR function.
	 */
	void cptrToNonExternCClassGlobal() {
		checkForErrorOnLIRLowering(
			R"(class Win { o: u8; }
               var g: cptr Win | () = ();)",
			{ "Invalid cptr type.", "nested non-extern(\"C\") class" },
			1
		);
	}

	/**
	 * @brief A variadic C parameter that C would promote fails the symbol's ABI query.
	 */
	void variadicParameterNotPromoted() {
		checkForErrorOnLIRLowering(
			R"(extern("C") {
                   @cffi_variadic_fixed_params(1)
                   fundecl printf(format: cptr char, value: i8) -> i32;
               }
               fun call(format: cptr char) -> i32 = printf(format, 5i8);)",
			{ "Variadic function parameter has to be promoted. Got `i8`, expected `i32`." },
			1
		);
	}

	/**
	 * @brief A variant has no C-ABI type, so it cannot be a parameter of a C function.
	 */
	void variantInCSignature() {
		checkForErrorOnLIRLowering(
			R"(extern("C") {
                   fundecl takeVariant(v: i64 | f64) -> i32;
               }
               fun call() -> i32 = takeVariant(1i64);)",
			{ "variants are not C-compatible" },
			1
		);
	}

	/**
	 * @brief A variant has no C-ABI type, so it cannot be the return type of a C function either.
	 */
	void variantCReturnType() {
		checkForErrorOnLIRLowering(
			R"(extern("C") {
                   fundecl giveVariant() -> i64 | f64;
               }
               fun call() -> i64 | f64 = giveVariant();)",
			{ "CABI function declaration has invalid return type. Reason: `variants are not "
			  "C-compatible`." },
			1
		);
	}

	/**
	 * @brief Every type of a C signature without a C-ABI type is reported, not only the first one.
	 */
	void severalInvalidCSignatureTypes() {
		checkForErrorOnLIRLowering(
			R"(extern("C") {
                   fundecl both(a: i64 | f64, b: i32, c: i64 | f64) -> i64 | f64;
               }
               fun call() -> i64 | f64 = both(1i64, 2i32, 3i64);)",
			{ "invalid parameter. Reason: `variants are not C-compatible`.",
			  "invalid return type. Reason: `variants are not C-compatible`." },
			3
		);
	}
};

TESTER_COMMON_MAIN("/src/compiler/core/lir/tests/")
