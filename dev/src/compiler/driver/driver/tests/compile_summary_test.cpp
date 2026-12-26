// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <driver/compile_summary.hpp>

#include <tester/tester.hpp>

#include <sstream>
#include <stdexcept>
#include <string>

using namespace compiler::driver;

class CompileSummaryTest final: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS CompileSummaryTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(successPrintsGreenOk);
		TESTER_ADD_TEST(failurePrintsRedError);
		TESTER_ADD_TEST(anyNonZeroCodeIsAFailure);
		TESTER_ADD_TEST(wrapperForwardsArgumentsAndExitCode);
		TESTER_ADD_TEST(wrapperPrintsErrorOnFailure);
		TESTER_ADD_TEST(wrapperPrintsNothingWhenHandlerThrows);
	}

private:
	static constexpr const char* OK_LINE    = "\033[32mOK: compilation finished\033[0m\n";
	static constexpr const char* ERROR_LINE = "\033[31mERROR: compilation failed\033[0m\n";

	void successPrintsGreenOk() {
		std::ostringstream out;
		ASSERT_EQUAL(0, printCompileSummary(0, out));
		ASSERT_EQUAL(std::string(OK_LINE), out.str());
	}

	void failurePrintsRedError() {
		std::ostringstream out;
		ASSERT_EQUAL(1, printCompileSummary(1, out));
		ASSERT_EQUAL(std::string(ERROR_LINE), out.str());
	}

	void anyNonZeroCodeIsAFailure() {
		for (const int code: { -1, 2, 255 }) {
			std::ostringstream out;
			ASSERT_EQUAL(code, printCompileSummary(code, out));
			ASSERT_EQUAL(std::string(ERROR_LINE), out.str());
		}
	}

	void wrapperForwardsArgumentsAndExitCode() {
		std::ostringstream out;
		int                seen    = -1;
		auto               handler = withCompileSummary(
			[&seen](const int value) -> int {
				seen = value;
				return 0;
			},
			out
		);
		ASSERT_EQUAL(0, handler(42));
		ASSERT_EQUAL(42, seen);
		ASSERT_EQUAL(std::string(OK_LINE), out.str());
	}

	void wrapperPrintsErrorOnFailure() {
		std::ostringstream out;
		auto               handler = withCompileSummary([]() -> int { return 3; }, out);
		ASSERT_EQUAL(3, handler());
		ASSERT_EQUAL(std::string(ERROR_LINE), out.str());
	}

	void wrapperPrintsNothingWhenHandlerThrows() {
		std::ostringstream out;
		auto               handler
		    = withCompileSummary([]() -> int { throw std::runtime_error("handler failed"); }, out);
		bool thrown = false;
		try {
			handler();
		} catch (const std::runtime_error&) { thrown = true; }
		ASSERT_TRUE(thrown);
		ASSERT_EQUAL(std::string(""), out.str());
	}
};

TESTER_COMMON_MAIN("/src/compiler/driver/driver/tests/");
