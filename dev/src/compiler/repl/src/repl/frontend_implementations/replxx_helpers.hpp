// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/types/ints.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace compiler::repl::replxx_helpers {
	/**
	 * Extract a word (identifier-like) ending at position \p pos in \p input.
	 * This is used, when we are at position pos and we want to extract a word
	 * that ends on this position.
	 */
	std::string extractWordEndingAt(const std::string& input, size_t pos);

	/**
	 * Extract all identifier-like tokens from \p text.
	 */
	std::vector<std::string> tokenizeIdentifiers(const std::string& text);

	/**
	 * Returns the position after a quoted literal, or input.size() if it is unfinished.
	 * The character at start must be a single or double quote. Triple quotes delimit
	 * multiline strings; backslashes escape the following character in every form.
	 */
	usize quotedLiteralEnd(std::string_view input, usize start);

	/**
	 * Compute indentation depth from unmatched braces up to \p cursor_pos.
	 * Braces inside strings or line comments are ignored.
	 */
	u64 computeBraceIndentDepth(const std::string& input, usize cursor_pos);

	/**
	 * Constructs a simplified string where every UTF-8 code point from the input
	 * is represented by exactly 1 byte.
	 * Single-byte characters are kept as-is, while multi-byte characters
	 * are replaced by a specified constant byte.
	 * This is needed because replxx highlighting callback gets as input array of bytes
	 * of the text and array of colors for characters to be printed. And it can happen
	 * that user paste some strange characters that occupy more than 1 byte. And this
	 * function converts input bytes into array of chars that map 1-1 with colors.
	 *
	 * @param input - a UTF-8 encoded string.
	 * @param constant_byte - the character to substitute for multi-byte code points.
	 * By default it is '\1' - doesn't fall into any category and will be default color.
	 * @return A string whose .length() perfectly matches the number of code points.
	 */
	std::string mapUtf8CodePoints(const std::string& input, char constant_byte = '\1');
}
