// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <artifacts/artifacts.hpp>

#include <string>
#include <vector>

namespace compiler::archiver {
	/**
	 * @brief Archiving options used for static library creation.
	 */
	struct ArchivingOptions final {
		/**
		 * @brief Path to an external archiver executable (for example, "ar" or "llvm-ar").
		 * When absent, the archive is written in-process.
		 * @note An external archiver cannot bundle `bundled_archives`.
		 */
		base::Optional<std::string> archiver_path;

		/**
		 * @brief Skip archive creation and keep compiler object artifacts.
		 */
		bool no_link = false;

		/**
		 * @brief Paths to static libraries (`.a`) whose members are copied into the output, so
		 * the output does not need to be linked against them.
		 */
		std::vector<std::string> bundled_archives = {};
	};

	/**
	 * @brief Archive given object files, plus every member of `options.bundled_archives`, into a
	 * single static library (.a). The archive is written in-process (deterministic, with a symbol
	 * table) unless `options.archiver_path` is set, in which case `<archiver> rcs` is used.
	 */
	[[nodiscard]]
	base::OkBad createArchive(
		const artifacts::FileArtifact&              output,
		const std::vector<artifacts::FileArtifact>& inputs,
		const ArchivingOptions&                     options
	);
}
