// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "atomic_file.hpp"

#include <base/except/exceptions.hpp>

#include <cerrno>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <tuple>
#include <utility>

namespace {
	// `std::ofstream` reports no error_code, so errno - which the implementation sets when the
	// underlying open or write fails - is all there is. The caller zeroes errno right before the
	// operation; if it is still zero, the platform told us nothing more than `fallback`.
	std::string streamFailureReason(const fs::FilePath& path, std::string_view fallback) {
		auto reason = errno != 0 ? std::error_code(errno, std::generic_category()).message()
		                         : std::string(fallback);
		return path.string() + ": " + reason;
	}
}

namespace fs {
	AtomicFile::AtomicFile(FilePath target, FilePath temp):
		  target(std::move(target)),
		  temp(std::move(temp)) {}

	AtomicFile AtomicFile::begin(const FilePath& target, const FilePath& temp) {
		// Absolute, but relative paths (the default `./duck_build/`) are fine to pass in.
		auto abs_target = target.absolute();
		auto abs_temp   = temp.absolute();
		if (!abs_target.isPhysical() || !abs_temp.isPhysical())
			CORE_PANIC("An atomic file must be on disk: ", target.string(), ", ", temp.string());
		// Normalized only to be compared: `link/..` names another folder than the normalized
		// path does when `link` is a symlink, so the paths are used as they are.
		const auto target_folder = abs_target.lexicallyNormal().parentPath();
		const auto temp_folder   = abs_temp.lexicallyNormal().parentPath();
		if (target_folder != temp_folder)
			CORE_PANIC(
				"An atomic file must be written in the folder of its target: ",
				target.string(),
				", ",
				temp.string()
			);
		if (abs_target.lexicallyNormal() == abs_temp.lexicallyNormal())
			CORE_PANIC("An atomic file needs a temporary path other than its target");
		return { std::move(abs_target), std::move(abs_temp) };
	}

	AtomicFile::AtomicFile(AtomicFile&& other) noexcept:
		  target(std::move(other.target)),
		  temp(std::move(other.temp)),
		  pending(std::exchange(other.pending, false)),
		  exceptions_at_begin(other.exceptions_at_begin) {}

	AtomicFile::~AtomicFile() {
		if (!pending) return;
		std::ignore = removeTemp();
		// While an exception unwinds the stack, the code that would have committed or discarded
		// the file never runs; anything else is a write that was forgotten.
		if (std::uncaught_exceptions() > exceptions_at_begin) return;
		CORE_ASSERT_NOEXCEPT(
			false, "An atomic file was neither committed nor discarded: ", target.string()
		);
	}

	std::expected<void, std::string> AtomicFile::removeTemp() const {
		std::error_code ec;
		std::filesystem::remove(temp.getPath(), ec);
		if (ec) return std::unexpected(temp.string() + ": " + ec.message());
		return {};
	}

	std::expected<void, std::string> AtomicFile::commit() && {
		CORE_ASSERT(pending, "An atomic file can be committed or discarded only once");
		pending = false;
		std::error_code ec;
		std::filesystem::rename(temp.getPath(), target.getPath(), ec);
		if (!ec) return {};
		std::ignore = removeTemp();
		return std::unexpected(target.string() + ": " + ec.message());
	}

	std::expected<void, std::string> AtomicFile::discard() && {
		CORE_ASSERT(pending, "An atomic file can be committed or discarded only once");
		pending = false;
		return removeTemp();
	}

	std::expected<void, std::string> writeFileAtomically(
		const FilePath& target, const FilePath& temp, std::span<const byte> content
	) {
		auto file = AtomicFile::begin(target, temp);
		{
			errno = 0;
			std::ofstream out(file.tempPath().getPath(), std::ios::binary | std::ios::trunc);
			if (!out) {
				auto reason = streamFailureReason(file.tempPath(), "could not be opened");
				std::ignore = std::move(file).discard();
				return std::unexpected(std::move(reason));
			}
			errno = 0;
			out.write(
				reinterpret_cast<const char*>(content.data()),
				static_cast<std::streamsize>(content.size())
			);
			// The close is part of the check: a stream buffers small writes, so a failure such
			// as a full disk often surfaces only when the buffer is flushed on close.
			out.close();
			if (!out) {
				auto reason = streamFailureReason(file.tempPath(), "could not be written");
				std::ignore = std::move(file).discard();
				return std::unexpected(std::move(reason));
			}
		}
		return std::move(file).commit();
	}
}
