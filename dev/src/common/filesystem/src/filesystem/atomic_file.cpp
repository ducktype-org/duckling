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
		auto abs_target = target.absolute().lexicallyNormal();
		auto abs_temp   = temp.absolute().lexicallyNormal();
		if (!abs_target.isPhysical() || !abs_temp.isPhysical())
			CORE_PANIC("An atomic file must be on disk: ", target.string(), ", ", temp.string());
		if (abs_target.parentPath() != abs_temp.parentPath())
			CORE_PANIC(
				"An atomic file must be written in the folder of its target: ",
				target.string(),
				", ",
				temp.string()
			);
		if (abs_target == abs_temp)
			CORE_PANIC("An atomic file needs a temporary path other than its target");
		return { std::move(abs_target), std::move(abs_temp) };
	}

	AtomicFile::AtomicFile(AtomicFile&& other) noexcept:
		  target(std::move(other.target)),
		  temp(std::move(other.temp)),
		  owns_temp(std::exchange(other.owns_temp, false)) {}

	AtomicFile::~AtomicFile() {
		if (!owns_temp) return;
		std::error_code ec;
		std::filesystem::remove(temp.getPath(), ec);
	}

	std::expected<void, std::string> AtomicFile::commit() && {
		CORE_ASSERT(owns_temp, "An atomic file can be committed only once");
		std::error_code ec;
		std::filesystem::rename(temp.getPath(), target.getPath(), ec);
		if (ec) return std::unexpected(target.string() + ": " + ec.message());
		owns_temp = false;
		return {};
	}

	std::expected<void, std::string> writeFileAtomically(
		const FilePath& target, const FilePath& temp, std::span<const byte> content
	) {
		auto file = AtomicFile::begin(target, temp);
		{
			errno = 0;
			std::ofstream out(file.tempPath().getPath(), std::ios::binary | std::ios::trunc);
			if (!out)
				return std::unexpected(streamFailureReason(file.tempPath(), "could not be opened"));
			errno = 0;
			out.write(
				reinterpret_cast<const char*>(content.data()), std::streamsize(content.size())
			);
			// The close is part of the check: a stream buffers small writes, so a failure such
			// as a full disk often surfaces only when the buffer is flushed on close.
			out.close();
			if (!out)
				return std::unexpected(streamFailureReason(file.tempPath(), "could not be written"));
		}
		return std::move(file).commit();
	}
}
