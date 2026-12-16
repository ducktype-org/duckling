// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "link.hpp"

#include <global_state/global_logger.hpp>
#include <time_stats/time_stats.hpp>

#include <diagnostic/logger.hpp>
#include <diagnostic/placeholder.hpp>
#include <filesystem/atomic_file.hpp>
#include <logger/file_failures.hpp>
#include <logger/logger.hpp>
#include <query_framework/context/context.hpp>
#include <system_command/system_command.hpp>

namespace compiler::linker {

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
		system_command::SystemCommand command(options.linker_path.copyValueOr("gcc"));

		for (const auto& object_file_path: inputs) command.addArg(object_file_path.path.native());

		command.addArgs(options.additional_link_options);
		command.addArgs(options.stdlib_link_options);  // Link the Duckling standard library.
		if (options.link_c_standard_library) {
			command.addArg("-lc");                     // Link the C standard library.
			command.addArg("-lm");                     // Link the C math library.
		}

		CORE_USER_LOG("Linking executable: ", output.path.name(), "\n");

		// The linker writes a temporary file that is put in place only after a successful link
		// (see `artifacts::FileArtifact::beginWrite`): another build sharing the folder - or a
		// user running the executable - never sees a half-written one, and a failed link leaves
		// the previous executable intact.
		auto executable = output.beginWrite();
		if (!executable.has_value()) {
			logger::reportFileFailure(
				logger::FileFailure::Error, "write the executable", executable.error()
			);
			return base::BAD;
		}
		command.addArg("-o");
		command.addArg(executable->tempPath().native());
		const bool linker_failed
		    = command.execute(system_command::SystemCommand::ExitCodeHandling::Warn) != 0;

		if (linker_failed) {
			if ((not query::Context::areWeInsideQuery()) and global_state::hasGlobalLogger()) {
				global_state::getGlobalLogger()->log(
					makeBox<dia::PlaceholderError>(
						"Linking of the final executable failed. See the linker output above. ",
						"The common reasons for this error may include missing main function "
						"(temporary "
						"feature), missing linker options related to external libraries or "
						"duplicated "
						"declaration not detected by the compiler."
					)
				);
			} else {
				CORE_USER_LOG(
					"\nWARNING: linker called inside a query or the global logger is not "
					"available. Falling back to the user logs for diagnostics.\n"
				);
				CORE_USER_LOG(
					"\nERROR: Linking of the final executable failed. See the linker output "
					"above. ",
					"The common reasons for this error may include missing main function "
					"(temporary "
					"feature), missing linker options related to external libraries or duplicated "
					"declaration not detected by the compiler.\n"
				);
			}
		}

		if (linker_failed) {
			logger::reportIfFailed(
				logger::FileFailure::Warning,
				"remove a temporary file",
				std::move(*executable).discard()
			);
			return base::BAD;
		}
		const bool committed = logger::reportIfFailed(
			logger::FileFailure::Error,
			"put the executable in place",
			std::move(*executable).commit()
		);
		return committed ? base::OK : base::BAD;
	}
}
