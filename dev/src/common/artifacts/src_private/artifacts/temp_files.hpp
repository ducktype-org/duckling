// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/collections/optional.hpp>

#include <filesystem/file_path.hpp>

#include <string>
#include <vector>

/**
 * The temporary files the cache writes its files through (see `fs::AtomicFile`). This is the
 * only place that knows how they are named.
 */
namespace artifacts::detail {
	/**
	 * @brief A fresh temporary path next to `target`: `<target name>.<random>.tmp`, with
	 * `TEMP_FILE_RANDOM_LENGTH` letters and digits in the random part.
	 */
	[[nodiscard]] fs::FilePath tempPathFor(const fs::FilePath& target);

	/**
	 * @brief If `path` is named the way `tempPathFor` names temporary files, the target it was
	 * made for, next to it.
	 */
	[[nodiscard]] base::Optional<fs::FilePath> targetOfTempFile(const fs::FilePath& path);

	/**
	 * @brief Finds the temporary files killed writes left of the files `names` in `dir`.
	 *
	 * @param names Paths relative to `dir`; a name like `bin/app` is looked for in `dir/bin`.
	 * Names that lead out of `dir` are skipped: what is written there is not the cache's.
	 */
	[[nodiscard]] std::vector<fs::FilePath> findTempFiles(
		const fs::FilePath& dir, const std::vector<std::string>& names
	);
}
