// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "file_failures.hpp"

#include "logger.hpp"

#include <base/str/str_utils.hpp>

namespace logger {
	std::string fileFailureMessage(
		FileFailure      severity,
		std::string_view what,
		std::string_view reason,
		std::string_view consequence
	) {
		const std::string_view level   = severity == FileFailure::Warning ? "Warning" : "Error";
		auto                   message = base::strConcat(level, ": could not ", what, ": ", reason);
		if (!consequence.empty()) message += base::strConcat(". ", consequence);
		return message;
	}

	void reportFileFailure(
		FileFailure      severity,
		std::string_view what,
		std::string_view reason,
		std::string_view consequence
	) {
		CORE_USER_LOG(fileFailureMessage(severity, what, reason, consequence), "\n");
	}

	bool reportIfFailed(
		FileFailure severity, std::string_view what, const std::expected<void, std::string>& result
	) {
		if (result.has_value()) return true;
		reportFileFailure(severity, what, result.error());
		return false;
	}
}
