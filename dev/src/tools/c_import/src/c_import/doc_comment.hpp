// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file doc_comment.hpp
 * @brief Turning C doc comments into plain text.
 */
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace c_import {

	/**
	 * @brief The text of a C doc comment, in any of Doxygen's block, line or trailing forms,
	 * without its markers and common indentation, as valid UTF-8.
	 */
	std::string cleanDocComment(std::string_view raw);

	/// Where a declaration is in its file: 1-based lines, and the 0-based column just past its end.
	struct SourceSpan final {
		std::size_t first_line = 0;
		std::size_t last_line  = 0;
		std::size_t end_column = 0;
	};

	/// A comment found in the source, with its 1-based first line (0 when there is none).
	struct SourceComment final {
		std::string text;
		std::size_t line = 0;
	};

	/**
	 * @brief The comment of the declaration at `span` in `source`: one after it on its last line,
	 * or one ending on the line right above it. With `plain`, ordinary comments count too, and so
	 * does one starting on the line right below the declaration and followed by a blank line, where
	 * headers such as zlib's document a declaration after it. Without `plain`, only Doxygen's
	 * comments count.
	 */
	SourceComment sourceDocComment(std::string_view source, SourceSpan span, bool plain);

}
