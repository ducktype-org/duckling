// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "cache_cleanup.hpp"

#include "cache_files.hpp"
#include "owned_list.hpp"
#include "temp_files.hpp"

#include <filesystem/file.hpp>
#include <logger/file_failures.hpp>
#include <logger/logger.hpp>

namespace artifacts::detail {
	bool removeOrWarn(const fs::FilePath& path) {
		const auto removed = fs::FileManager::removeEntry(path);
		if (removed.has_value()) return true;
		logger::reportFileFailure(
			logger::FileFailure::Warning, "remove an artifact", removed.error()
		);
		return false;
	}

	bool removeOwnedContents(const fs::FilePath& dir) {
		bool                     all_removed   = true;
		std::vector<std::string> written_names = cacheFileNames(dir);
		const auto               list          = readOwnedList(dir);
		for (const auto& entry: list.has_value() ? list->entries : std::vector<OwnedEntry>{}) {
			if (!isOwnable(dir, entry.name)) continue;
			if (entry.kind == OWNED_FILE) written_names.push_back(entry.name);
			const auto path = dir / fs::FilePath(entry.name);

			switch (path.entryKind()) {
			case fs::EntryKind::Directory:
				if (entry.kind != OWNED_COLLECTION) break;
				all_removed &= removeOwnedContents(path);
				// Fails if something is left inside - which is not ours, so the folder stays.
				std::ignore = fs::FileManager::removeEntry(path);
				break;
			case fs::EntryKind::File:
				if (entry.kind == OWNED_FILE) all_removed &= removeOrWarn(path);
				break;
			case fs::EntryKind::Missing:
			case fs::EntryKind::Symlink:
			case fs::EntryKind::Other:
			case fs::EntryKind::Unknown:
				break;
			default:
				CORE_PANIC("Unhandled EntryKind");
			}
		}

		// Whatever killed writes left of the artifacts and of the cache's own files.
		for (const auto& temp_file: findTempFiles(dir, written_names)) removeOrWarn(temp_file);

		for (int i = 0; i < static_cast<int>(CacheFile::COUNT); i++) {
			// The list goes last: while anything it names is still there, it has to stay.
			if (CacheFile(i) == CacheFile::OwnedList) continue;
			all_removed &= removeOrWarn(cacheFilePath(dir, CacheFile(i)));
		}
		if (all_removed) all_removed = removeOrWarn(cacheFilePath(dir, CacheFile::OwnedList));
		return all_removed;
	}
}
