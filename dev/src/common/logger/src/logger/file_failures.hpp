// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <expected>
#include <string>
#include <string_view>

/**
 * Messages telling the user that an operation on a file failed - a file that cannot be read,
 * written, created or removed. Every such message has one form, so that the user sees them
 * alike wherever they come from:
 *
 *     Warning: could not write a debug dump: /build/main.ll: No space left on device
 *     Error: could not write the object file: /build/main.o: Permission denied
 *
 * A warning is for a failure the compilation goes on after (a debug dump, the cache); an error
 * is for one that fails what the user asked for.
 */
namespace logger {
	enum class FileFailure {
		/**
		 * @brief The compilation goes on without the file.
		 */
		Warning,
		/**
		 * @brief What the user asked for has failed.
		 */
		Error,
	};

	/**
	 * @brief The message for a failed operation on a file, without a trailing newline: e.g.
	 * `Error: could not write the object file: <reason>`.
	 *
	 * For code that prints it itself or passes it on; `reportFileFailure` logs it.
	 * @param what What was being done, as it follows "could not": "write the object file".
	 * @param reason Why it failed: usually the error of the `std::expected` the operation
	 * returned, which starts with the path.
	 * @param consequence What follows for the user, as a sentence, if that is not plain from
	 * the severity: "The next build will not be able to reuse it."
	 */
	[[nodiscard]] std::string fileFailureMessage(
		FileFailure      severity,
		std::string_view what,
		std::string_view reason,
		std::string_view consequence = ""
	);

	/**
	 * @brief Tells the user, with `CORE_USER_LOG`, that an operation on a file failed. See
	 * `fileFailureMessage`.
	 */
	void reportFileFailure(
		FileFailure      severity,
		std::string_view what,
		std::string_view reason,
		std::string_view consequence = ""
	);

	/**
	 * @brief `reportFileFailure` if `result` holds a failure; nothing otherwise.
	 * @return Whether `result` succeeded.
	 */
	bool reportIfFailed(
		FileFailure severity, std::string_view what, const std::expected<void, std::string>& result
	);
}
