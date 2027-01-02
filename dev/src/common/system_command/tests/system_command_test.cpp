// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <system_command/system_command.hpp>
#include <tester/tester.hpp>

#include <system_error>

class SystemCommandTests final: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS SystemCommandTests

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(exitCode);
		TESTER_ADD_TEST(startErrors);
		TESTER_ADD_TEST(startedProgramIsNotAStartError);
	}

private:
	void exitCode() {
		// Do NOT use `true` nor `false`: they are shell built-ins, and not executables.
		auto true_ec = system_command::SystemCommand("/bin/ls").execute();
		assertTrue(true_ec == 0, "/bin/ls command should return 0");
		auto false_ec = system_command::SystemCommand("/i-really-hope-this-is-not-executable")
		                    .execute(system_command::SystemCommand::ExitCodeHandling::Ignore);
		assertTrue(false_ec != 0, "not-executable shouldn't return 0 command should return 1");

		assertThrows<base::Panic>(
			[&]() {
				[[maybe_unused]] auto rc
			        = system_command::SystemCommand("/i-really-hope-this-is-not-executable")
			              .execute();
			},
			"command should panic on non-zero exit code"
		);
	}

	void startErrors() {
		using system_command::SystemCommand;

		// `Panic` applies only to a program that was started, so none of these may throw.
		const auto missing = SystemCommand("/i-really-hope-this-is-not-executable")
		                         .tryExecute(SystemCommand::ExitCodeHandling::Panic);
		ASSERT_TRUE(not missing.has_value());
		ASSERT_TRUE(missing.error() == std::errc::no_such_file_or_directory);

		const auto missing_in_path = SystemCommand("i-really-hope-this-is-not-in-path")
		                                 .tryExecute(SystemCommand::ExitCodeHandling::Panic);
		ASSERT_TRUE(not missing_in_path.has_value());
		ASSERT_TRUE(missing_in_path.error() == std::errc::no_such_file_or_directory);

		const auto not_executable
		    = SystemCommand("/etc/passwd").tryExecute(SystemCommand::ExitCodeHandling::Panic);
		ASSERT_TRUE(not not_executable.has_value());
		ASSERT_TRUE(not_executable.error() == std::errc::permission_denied);
	}

	void startedProgramIsNotAStartError() {
		using system_command::SystemCommand;

		const auto run_shell = [](const std::string& script) {
			return SystemCommand("/bin/sh").addArg("-c").addArg(script).tryExecute(
				SystemCommand::ExitCodeHandling::Ignore
			);
		};

		const auto success = run_shell("exit 0");
		ASSERT_TRUE(success.has_value());
		ASSERT_EQUAL(0, *success);

		const auto failure = run_shell("exit 3");
		ASSERT_TRUE(failure.has_value());
		ASSERT_EQUAL(3, *failure);

		const auto killed = run_shell("kill -KILL $$");
		ASSERT_TRUE(killed.has_value());
		ASSERT_EQUAL(-1, *killed);
	}
};


TESTER_COMMON_MAIN("/src/compiler/driver/tests/")
