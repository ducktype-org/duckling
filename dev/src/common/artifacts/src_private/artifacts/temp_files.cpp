// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "temp_files.hpp"

#include "owned_list.hpp"

#include <artifacts/module_flags/module_flags.hpp>
#include <filesystem/file.hpp>

#include <algorithm>
#include <cctype>
#include <map>
#include <random>
#include <set>
#include <string_view>

namespace artifacts::detail {
	namespace {
		constexpr std::string_view TEMP_SUFFIX = ".tmp";
		constexpr std::string_view NAME_CHARS
		    = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
	}

	fs::FilePath tempPathFor(const fs::FilePath& target) {
		// Thread-local: builds write from many threads, which must not share one generator.
		thread_local std::mt19937            rng(std::random_device{}());
		std::uniform_int_distribution<usize> dist(0, NAME_CHARS.size() - 1);

		std::string name = target.fileName() + '.';
		for (usize i = 0; i < TEMP_FILE_RANDOM_LENGTH; i++)
			name.push_back(NAME_CHARS.at(dist(rng)));
		name.append(TEMP_SUFFIX);
		return target.parentPath() / fs::FilePath(name);
	}

	base::Optional<fs::FilePath> targetOfTempFile(const fs::FilePath& path) {
		const auto name = path.fileName();
		if (!name.ends_with(TEMP_SUFFIX)) return {};
		const std::string_view without_suffix(name.data(), name.size() - TEMP_SUFFIX.size());
		const auto             dot = without_suffix.rfind('.');
		if (dot == std::string_view::npos || dot == 0) return {};
		const auto random = without_suffix.substr(dot + 1);
		const bool is_random
		    = random.size() == TEMP_FILE_RANDOM_LENGTH && std::ranges::all_of(random, [](char c) {
				  return std::isalnum(static_cast<unsigned char>(c)) != 0;
			  });
		if (!is_random) return {};
		return path.parentPath() / fs::FilePath(std::string(without_suffix.substr(0, dot)));
	}

	std::vector<fs::FilePath> findTempFiles(
		const fs::FilePath& dir, const std::vector<std::string>& names
	) {
		std::map<fs::FilePath, std::set<std::string>> targets_by_folder;
		for (const auto& name: names) {
			if (!staysInsideCollection(name)) continue;
			const auto path = dir / fs::FilePath(name);
			targets_by_folder[path.parentPath()].insert(path.fileName());
		}

		std::vector<fs::FilePath> temp_files;
		for (const auto& [folder, targets]: targets_by_folder) {
			const auto entries = fs::File::open(folder).and_then([](const fs::File& file) {
				return file.listFilePaths();
			});
			if (!entries.has_value()) continue;
			for (const auto& entry: entries.value()) {
				const auto target = targetOfTempFile(entry);
				if (target.has_value() && targets.contains(target.value().fileName()))
					temp_files.push_back(entry);
			}
		}
		return temp_files;
	}
}
