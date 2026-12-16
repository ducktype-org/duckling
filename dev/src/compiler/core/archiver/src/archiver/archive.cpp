// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "archive.hpp"

#include <global_state/global_logger.hpp>
#include <time_stats/time_stats.hpp>

#include <base/config/target_info.hpp>

#include <diagnostic/logger.hpp>
#include <diagnostic/placeholder.hpp>
#include <filesystem/atomic_file.hpp>
#include <logger/file_failures.hpp>
#include <logger/logger.hpp>
#include <query_framework/context/context.hpp>
#include <system_command/system_command.hpp>

namespace compiler::archiver {
	base::OkBad createArchive(
		const artifacts::FileArtifact&              output,
		const std::vector<artifacts::FileArtifact>& inputs,
		const ArchivingOptions&                     options
	) {
		time_stats::TrackCategoryTime linking_time(time_stats::TimeCategories::Linking);

		// `ar rcs <archive> <objs...>` — standard POSIX archive tool invocation.
		// r: insert with replace, c: silently create missing archive, s: write symbol index.
		system_command::SystemCommand command(options.archiver_path.copyValueOr("ar"));
		command.addArg("rcs");

#if BASE_TARGET_OS_MACOS
		// Apple's cctools `ar` stamps each member with its mtime and the current uid/gid, so
		// re-archiving the same objects yields different bytes and every consumer of the archive
		// hash sees a spurious change. It has no deterministic flag (`-D` is rejected); the
		// cctools mechanism is this environment variable, which zeroes all three.
		command.addEnv("ZERO_AR_DATE", "1");
#endif

		CORE_USER_LOG("Archiving static library: ", output.path.name(), "\n");

		// `ar` writes a fresh temporary archive that is put in place only after `ar` succeeds (see
		// `artifacts::FileArtifact::beginWrite`). A fresh file keeps `ar r` from updating the
		// members of a previous archive, another build sharing the folder never reads a
		// half-written archive, and a failed `ar` leaves the previous one intact.
		auto archive = output.beginWrite();
		if (!archive.has_value()) {
			logger::reportFileFailure(
				logger::FileFailure::Error, "write the archive", archive.error()
			);
			return base::BAD;
		}
		command.addArg(archive->tempPath().native());
		for (const auto& object_file_path: inputs) command.addArg(object_file_path.path.native());
		const bool archiver_failed
		    = command.execute(system_command::SystemCommand::ExitCodeHandling::Warn) != 0;

		if (archiver_failed) {
			if ((not query::Context::areWeInsideQuery()) and global_state::hasGlobalLogger()) {
				global_state::getGlobalLogger()->log(
					makeBox<dia::PlaceholderError>(
						"Archiving of the static library failed. See the archiver output above.",
						"Check that the selected archiver is installed and accessible via PATH."
					)
				);
			} else {
				CORE_USER_LOG(
					"\nERROR: Archiving of the static library failed. See the archiver output "
					"above.\n"
				);
			}
		}

		if (archiver_failed) {
			logger::reportIfFailed(
				logger::FileFailure::Warning,
				"remove a temporary file",
				std::move(*archive).discard()
			);
			return base::BAD;
		}
		const bool committed = logger::reportIfFailed(
			logger::FileFailure::Error, "put the archive in place", std::move(*archive).commit()
		);
		return committed ? base::OK : base::BAD;
	}
}
