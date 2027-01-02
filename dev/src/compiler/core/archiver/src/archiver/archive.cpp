// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "archive.hpp"

#include <global_state/global_logger.hpp>
#include <time_stats/time_stats.hpp>

#include <base/config/target_info.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/logger.hpp>
#include <diagnostic/placeholder.hpp>
#include <logger/logger.hpp>
#include <query_framework/context/context.hpp>
#include <system_command/system_command.hpp>

#include <string>

namespace compiler::archiver {
	namespace {
		void logArchivingError(const std::string& header, const std::string& description) {
			if ((not query::Context::areWeInsideQuery()) and global_state::hasGlobalLogger()) {
				global_state::getGlobalLogger()->log(
					makeBox<dia::PlaceholderError>(header, description)
				);
			} else {
				CORE_USER_LOG("\nERROR: ", header, "\n", description, "\n");
			}
		}
	}

	base::OkBad createArchive(
		const artifacts::FileArtifact&              output,
		const std::vector<artifacts::FileArtifact>& inputs,
		const ArchivingOptions&                     options
	) {
		time_stats::TrackCategoryTime linking_time(time_stats::TimeCategories::Linking);

		// Artifact Manager can pre-create an empty file for this artifact path.
		// Also remove any existing .a so `ar rcs` builds a clean archive from current objects,
		// instead of updating/reusing members from a previous archive.
		if (output.file.exists()) {
			auto deleted = fs::FileManager::deleteFile(output.file);
			if (!deleted && output.file.exists()) {
				logArchivingError(
					"Archiving of the static library failed.",
					"Could not remove existing output file before invoking the archiver. "
					"Check filesystem permissions for the artifacts directory."
				);
				return base::BAD;
			}
		}

		const auto archiver = options.archiver_path.copyValueOr("ar");

		// `ar rcs <archive> <objs...>` — standard POSIX archive tool invocation.
		// r: insert with replace, c: silently create missing archive, s: write symbol index.
		system_command::SystemCommand command(archiver);
		command.addArg("rcs");
		command.addArg(output.file.getFilePath().native());

#if BASE_TARGET_OS_MACOS
		// Apple's cctools `ar` stamps each member with its mtime and the current uid/gid, so
		// re-archiving the same objects yields different bytes and every consumer of the archive
		// hash sees a spurious change. It has no deterministic flag (`-D` is rejected); the
		// cctools mechanism is this environment variable, which zeroes all three.
		command.addEnv("ZERO_AR_DATE", "1");
#endif

		for (const auto& object_file_path: inputs)
			command.addArg(object_file_path.file.getFilePath().native());

		CORE_USER_LOG("Archiving static library: ", output.file.getFilePath().name(), "\n");

		const auto exit_code
		    = command.tryExecute(system_command::SystemCommand::ExitCodeHandling::Warn);

		if (not exit_code.has_value()) {
			logArchivingError(
				base::strConcat(
					"Could not start the archiver `", archiver, "`: ", exit_code.error().message()
				),
				options.archiver_path.has_value()
					? "This archiver was selected with the `--archiver` option "
					  "(`archive_options.archiver` in a `compile_packages` manifest). Make sure "
					  "that it is an executable program, given as a path or as a name available "
					  "in PATH."
					: "The compiler uses it to create static libraries, including the standard "
					  "library. Make sure that it is installed and available in PATH."
			);
			return base::BAD;
		}

		if (exit_code.value() != 0) {
			logArchivingError(
				"Archiving of the static library failed. See the archiver output above.",
				options.archiver_path.has_value()
					? "Make sure that the archiver accepts the same arguments as `ar rcs`."
					: ""
			);
			return base::BAD;
		}

		return base::OK;
	}
}
