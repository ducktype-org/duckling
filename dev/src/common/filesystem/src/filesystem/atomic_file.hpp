// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "file_path.hpp"

#include <base/types/ints.hpp>

#include <expected>
#include <span>
#include <string>

namespace fs {
	/**
	 * @brief A file written under a temporary name, which appears under its real name only once
	 * it is complete.
	 *
	 * The writer - this program, or a tool such as a linker - creates the file at `tempPath()`,
	 * and `commit` renames it to the target. A rename within one folder is atomic, so a reader
	 * sees either the previous file or the new one, never a part of it, and concurrent writers
	 * cannot mix their bytes: the last commit wins, whole. An `AtomicFile` destroyed without
	 * `commit` removes the temporary file, which keeps the previous file as it was.
	 *
	 * This guards against other processes and against a write that fails or is killed midway,
	 * not against a power loss: nothing is synced to the disk.
	 *
	 * A process killed before `commit` leaves the temporary file behind. Its name is chosen by
	 * the caller, so that the caller can recognise such a file later and remove it.
	 *
	 * ### Example:
	 * ```cpp
	 * auto output = fs::AtomicFile::begin(target, temp);
	 * runLinker("-o", output.tempPath());
	 * if (linker_failed) return;  // `output` removes what the linker left at `temp`
	 * auto committed = std::move(output).commit();
	 * ```
	 */
	class AtomicFile final {
	public:
		/**
		 * @brief Starts writing `target` through the temporary file `temp`. Nothing is created
		 * yet: the writer creates `temp`.
		 * @note Both paths must be physical and in the same folder - a rename between folders
		 * can cross filesystems, and is then not atomic. Anything else panics.
		 */
		[[nodiscard]]
		static AtomicFile begin(const FilePath& target, const FilePath& temp);

		AtomicFile(AtomicFile&& other) noexcept;
		AtomicFile(const AtomicFile&)            = delete;
		AtomicFile& operator=(const AtomicFile&) = delete;
		AtomicFile& operator=(AtomicFile&&)      = delete;

		/**
		 * @brief Removes the temporary file, unless it was committed.
		 */
		~AtomicFile();

		/**
		 * @brief Where the writer creates the file.
		 */
		[[nodiscard]]
		const FilePath& tempPath() const noexcept {
			return temp;
		}

		/**
		 * @brief The file this one replaces once committed.
		 */
		[[nodiscard]]
		const FilePath& targetPath() const noexcept {
			return target;
		}

		/**
		 * @brief Puts the file written at `tempPath()` in place of the target.
		 * @return Nothing on success, or a message describing why the file could not be put in
		 * place (e.g. the writer did not create it). The temporary file is removed either way.
		 */
		[[nodiscard]]
		std::expected<void, std::string> commit() &&;

	private:
		AtomicFile(FilePath target, FilePath temp);

		FilePath target;
		FilePath temp;
		/**
		 * @brief False once the temporary file was committed or handed over to another
		 * `AtomicFile`: there is nothing left for the destructor to remove.
		 */
		bool owns_temp = true;
	};

	/**
	 * @brief Writes `content` as the file `target` through the temporary file `temp` (see
	 * `AtomicFile`).
	 * @return Nothing on success, or a message describing why the file could not be written.
	 */
	[[nodiscard]]
	std::expected<void, std::string> writeFileAtomically(
		const FilePath& target, const FilePath& temp, std::span<const byte> content
	);
}
