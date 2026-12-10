// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "replxx_helpers.hpp"

#include <base/types/ints.hpp>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace compiler::repl::replxx_helpers {
	std::string extractWordEndingAt(const std::string& input, size_t pos) {
		if (pos == 0 || pos > input.length()) return "";

		size_t start = pos;
		while (start > 0
		       && (std::isalnum(static_cast<unsigned char>(input[start - 1]))
		           || input[start - 1] == '_')) {
			--start;
		}

		return input.substr(start, pos - start);
	}

	std::vector<std::string> tokenizeIdentifiers(const std::string& text) {
		std::vector<std::string> tokens;
		std::string              current;
		for (char ch: text) {
			if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_') {
				current += ch;
			} else if (!current.empty()) {
				tokens.push_back(std::move(current));
				current.clear();
			}
		}
		if (!current.empty()) tokens.push_back(std::move(current));
		return tokens;
	}

	usize quotedLiteralEnd(std::string_view input, usize start) {
		const usize delimiter_size = input.substr(start, 3) == "\"\"\"" ? 3 : 1;
		const auto  delimiter      = input.substr(start, delimiter_size);
		usize       i              = start + delimiter_size;
		while (i < input.size()) {
			if (input.substr(i, delimiter_size) == delimiter) return i + delimiter_size;
			if (input[i] == '\\') {
				++i;
				if (i < input.size()) ++i;
			} else {
				++i;
			}
		}
		return input.size();
	}

	u64 computeBraceIndentDepth(const std::string& input, usize cursor_pos) {
		u64        depth  = 0;
		const auto prefix = std::string_view(input).substr(0, std::min(cursor_pos, input.size()));

		bool in_single_line_comment  = false;
		u64  multiline_comment_depth = 0;

		for (usize i = 0; i < prefix.size(); ++i) {
			const char ch = input[i];

			if (in_single_line_comment) {
				if (ch == '\n') in_single_line_comment = false;
				continue;
			}

			bool has_next = (i + 1 < cursor_pos && i + 1 < input.size());
			char next_ch  = has_next ? input[i + 1] : '\0';

			if (ch == '#' && next_ch == '{') {
				multiline_comment_depth++;
				++i;  // Skip the '{'
				continue;
			}

			if (ch == '#' && next_ch == '}') {
				if (multiline_comment_depth > 0) {
					multiline_comment_depth--;
					++i;  // Skip the '}'
					continue;
				}
			}

			if (ch == '#') {
				in_single_line_comment = true;
				continue;
			}

			if (multiline_comment_depth > 0) continue;

			if (ch == '\'' || ch == '"') {
				i = quotedLiteralEnd(prefix, i) - 1;
				continue;
			}

			if (ch == '{')
				++depth;
			else if (ch == '}')
				depth = std::max((u64) 0, depth - 1);
		}

		return depth;
	}

	std::string mapUtf8CodePoints(const std::string& input, char constant_byte) {
		std::string result;

		result.reserve(input.length());

		for (size_t i = 0; i < input.length(); ++i) {
			auto c = static_cast<unsigned char>(input[i]);

			if ((c & 0x80) == 0x00) {
				// 1-byte code point (ASCII: 0xxxxxxx)
				result.push_back(input[i]);
			} else if ((c & 0xC0) == 0xC0) {
				// Leading byte of a multi-byte code point (11xxxxxx)
				// We substitute it with our chosen constant byte.
				result.push_back(constant_byte);
			} else {
				// Continuation byte (10xxxxxx)
				// We simply ignore these, so the multi-byte code point
				// only contributes exactly 1 byte to the `result` string.
			}
		}

		return result;
	}
}
