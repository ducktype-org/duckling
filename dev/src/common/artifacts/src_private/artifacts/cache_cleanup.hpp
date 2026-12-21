// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <filesystem/file_path.hpp>

#include <string>

namespace artifacts::detail {
	/**
	 * @brief Removes `path` - the entry itself, never a symlink's target - warning if that fails.
	 * @return False if `path` could not be removed; a missing `path` counts as removed.
	 */
	bool removeOrWarn(const fs::FilePath& path);

	/**
	 * @brief Removes what the cache owns in `dir`, and nothing else: the entries its owned list
	 * names (descending into owned sub-collections), then the cache's own files and whatever
	 * temporary files a killed write left of them (see `findTempFiles`): such a file belongs to
	 * whoever owns the file it was written for.
	 *
	 * Only what is certainly the cache's is removed: an entry that turns out to be something
	 * else than it was recorded as, or that cannot be checked, is left alone.
	 *
	 * @return False if something owned could not be removed. The list is then kept, so the
	 * next cleanup still knows about it.
	 */
	bool removeOwnedContents(const fs::FilePath& dir);
}
