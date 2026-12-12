// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/types/ints.hpp>

namespace artifacts {
	/**
	 * @brief If true, the root ArtifactCollection validates the stored build id
	 * against the current compiler's BUILD_ID and wipes the directory on mismatch.
	 *
	 * Compile-time constant - flip locally when debugging artifact formats across
	 * compiler builds.
	 */
	constexpr bool CHECK_BUILD_ID = true;

	/**
	 * @brief Length of the random part in the name of a temporary file the cache writes,
	 * `<name>.<random>.tmp` (see `FileArtifact::write`).
	 *
	 * The cleanup recognises a temporary file a killed build left by this exact length, so a
	 * user's `app.backup.tmp` next to an `app` is not taken for one. Changing it makes the
	 * cleanup miss the temporary files left by builds of the compiler before the change.
	 */
	constexpr usize TEMP_FILE_RANDOM_LENGTH = 16;
}
