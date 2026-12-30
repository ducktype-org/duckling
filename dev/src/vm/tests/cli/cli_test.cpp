// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <vm_tester_utils.hpp>

#include <base/str/str_utils.hpp>

#include <vm/cli.hpp>

#include <limits>

/**
 * @brief What belongs here: the exit code returned by `cli()` in safe and fast modes.
 * Call `cli()` directly to check the full `int` before the OS can truncate it.
 *
 * Tests of the value `main` returns inside the VM belong in `runtime/functions/`.
 * Tests that launch `VM run` and check its arguments, exit status, stdout or stderr belong in
 * `integration_tests/vm/cli/`.
 */
class VmCliTest: public VmRuntimeTestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS VmCliTest

public:
	explicit VM_RUNTIME_TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(safeModeExitCode);
		TESTER_ADD_TEST(fastModeExitCode);
	}

private:
	void safeModeExitCode() { checkExitCodes(vm::api::ProcessMode::Safe); }

	void fastModeExitCode() { checkExitCodes(vm::api::ProcessMode::Fast); }

	void checkExitCodes(vm::api::ProcessMode mode) {
		const auto check = [this, mode](i64 value, int expected) {
			const auto program = inlineDbc(
				"exit_code",
				base::strConcat(
					"function main {} -> { i64 } { mov_p64_imm ret0, ", value, "; ret; }"
				)
			);
			const int actual = cli({ program }, {}, { .mode = mode });
			ASSERT_EQUAL_PRINT(expected, actual);
		};

		check(1'337, 1'337);
		check(-1, -1);

		using Int = std::numeric_limits<int>;
		if constexpr (Int::digits < std::numeric_limits<i64>::digits) {
			check(static_cast<i64>(Int::max()) + 1, Int::min());
			check(static_cast<i64>(Int::min()) - 1, Int::max());
		}
	}
};

TESTER_COMMON_MAIN("/src/vm/tests/cli/");
