// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "link.hpp"

#include <global_state/global_logger.hpp>
#include <time_stats/time_stats.hpp>

#include <base/str/str_utils.hpp>

#include <diagnostic/logger.hpp>
#include <diagnostic/placeholder.hpp>
#include <logger/logger.hpp>
#include <query_framework/context/context.hpp>
#include <system_command/system_command.hpp>

#include <string>

namespace compiler::linker {

	namespace {
		void logLinkingError(const std::string& header, const std::string& description) {
			if ((not query::Context::areWeInsideQuery()) and global_state::hasGlobalLogger()) {
				global_state::getGlobalLogger()->log(
					makeBox<dia::PlaceholderError>(header, description)
				);
			} else {
				CORE_USER_LOG(
					"\nWARNING: linker called inside a query or the global logger is not "
					"available. Falling back to the user logs for diagnostics.\n"
				);
				CORE_USER_LOG("\nERROR: ", header, "\n", description, "\n");
			}
		}
	}

	base::OkBad linkExecutable(
		const artifacts::FileArtifact&              output,
		const std::vector<artifacts::FileArtifact>& inputs,
		const LinkingOptions&                       options
	) {
		time_stats::TrackCategoryTime linking_time(time_stats::TimeCategories::Linking);

		// Link the object file.
		// Use the default system linker if the linker is not set - for Ubuntu it is advised to use
		// gcc. Related research links:
		// https://www.reddit.com/r/ProgrammingLanguages/comments/kji3k3/comment/ggx1ftq/
		// https://github.com/rust-lang/rust/issues/71519
		// https://github.com/rust-lang/rust/blob/c62239aeb3ba7781a6d7f7055523c1e8c22b409c/compiler/rustc_codegen_ssa/src/back/link.rs#L1442
		const auto linker = options.linker_path.copyValueOr("gcc");

		system_command::SystemCommand command(linker);

		for (const auto& object_file_path: inputs)
			command.addArg(object_file_path.file.getFilePath().native());

		command.addArgs(options.additional_link_options);
		command.addArgs(options.stdlib_link_options);  // Link the Duckling standard library.
		if (options.link_c_standard_library) {
			command.addArg("-lc");                     // Link the C standard library.
			command.addArg("-lm");                     // Link the C math library.
		}

		command.addArg("-o");
		command.addArg(output.file.getFilePath().native());

		CORE_USER_LOG("Linking executable: ", output.file.getFilePath().name(), "\n");

		const auto exit_code
		    = command.tryExecute(system_command::SystemCommand::ExitCodeHandling::Warn);

		if (not exit_code.has_value()) {
			logLinkingError(
				base::strConcat(
					"Could not start the linker `", linker, "`: ", exit_code.error().message()
				),
				options.linker_path.has_value()
					? "This linker was selected with the `--linker` option "
					  "(`linking_options.linker` in a `compile_packages` manifest). Make sure "
					  "that it is an executable program, given as a path or as a name available "
					  "in PATH."
					: "The compiler uses it to create executables. Make sure that it is installed "
					  "and available in PATH, or select another linker with the `--linker` option "
					  "(`linking_options.linker` in a `compile_packages` manifest)."
			);
			return base::BAD;
		}

		if (exit_code.value() != 0) {
			logLinkingError(
				"Linking of the final executable failed. See the linker output above.",
				"The common reasons for this error may include missing main function (temporary "
				"feature), missing linker options related to external libraries or duplicated "
				"declaration not detected by the compiler."
			);
			return base::BAD;
		}

		return base::OK;
	}
}
