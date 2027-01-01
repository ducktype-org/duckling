// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "replxx_helpers.hpp"

#include <base/types/ints.hpp>

#include <unicode_classification/classifications.hpp>

#include <unicode/utf8.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace compiler::repl::replxx_helpers {
	namespace {
		usize blockCommentOpeningLength(std::string_view input) {
			const auto* bytes  = reinterpret_cast<const uint8_t*>(input.data());
			usize       offset = 1;  // Skip '#'.
			bool        first  = true;
			while (offset < input.size()) {
				if (input.at(offset) == '{') return offset + 1;

				UChar32 codepoint{};
				U8_NEXT(bytes, offset, input.size(), codepoint);
				const auto& characters = first ? unicode::Classifications::name_start
				                               : unicode::Classifications::name_continue;
				if (!characters.contains(codepoint)) return 0;
				first = false;
			}
			return 0;
		}
	}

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

	u64 computeBraceIndentDepth(const std::string& input, usize cursor_pos) {
		u64  depth           = 0;
		bool in_single_quote = false;
		bool in_double_quote = false;
		bool escape_next     = false;

		bool        in_single_line_comment = false;
		std::string block_comment_closer;
		usize       block_comment_depth = 0;
		const auto  prefix              = std::string_view(input).substr(0, cursor_pos);

		for (usize i = 0; i < prefix.size(); ++i) {
			const char ch = prefix.at(i);

			if (!block_comment_closer.empty()) {
				if (prefix.substr(i).starts_with(block_comment_closer)) {
					i += block_comment_closer.size() - 1;
					if (--block_comment_depth == 0) block_comment_closer.clear();
				} else if (block_comment_closer == "#}" && prefix.substr(i).starts_with("#{")) {
					// Only unnamed block comments nest, as in the lexer.
					++i;
					++block_comment_depth;
				}
				continue;
			}

			if (escape_next) {
				escape_next = false;
				continue;
			}

			if (in_single_line_comment) {
				if (ch == '\n') in_single_line_comment = false;
				continue;
			}

			if (in_single_quote) {
				if (ch == '\\')
					escape_next = true;
				else if (ch == '\'')
					in_single_quote = false;
				continue;
			}

			if (in_double_quote) {
				if (ch == '\\')
					escape_next = true;
				else if (ch == '"')
					in_double_quote = false;
				continue;
			}

			if (ch == '#') {
				const auto opening_length = blockCommentOpeningLength(prefix.substr(i));
				if (opening_length > 0) {
					block_comment_closer        = prefix.substr(i, opening_length);
					block_comment_closer.back() = '}';
					block_comment_depth         = 1;
					i += opening_length - 1;
				} else {
					in_single_line_comment = true;
				}
				continue;
			}

			if (ch == '\'') {
				in_single_quote = true;
				continue;
			}

			if (ch == '"') {
				in_double_quote = true;
				continue;
			}

			if (ch == '{')
				++depth;
			else if (ch == '}')
				depth = std::max((u64) 0, depth - 1);
		}

		return depth;
	}

	usize utf8ByteOffset(const std::string& input, usize codepoint_pos) {
		usize offset = 0;
		for (usize i = 0; i < codepoint_pos && offset < input.size(); ++i)
			U8_FWD_1(input.data(), offset, input.size());
		return offset;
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
