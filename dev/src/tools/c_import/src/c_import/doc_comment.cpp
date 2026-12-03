// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "doc_comment.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <span>
#include <vector>

namespace c_import {

	namespace {

		constexpr std::array<std::string_view, 10> OPENING_MARKERS{
			"/**<", "/*!<", "///<", "//!<", "/**", "/*!", "///", "//!", "/*", "//",
		};

		constexpr std::array<std::string_view, 4> DOC_MARKERS{ "/**", "/*!", "///", "//!" };

		constexpr std::array<std::string_view, 4> TRAILING_MARKERS{ "/**<", "/*!<", "///<", "//!<" };

		std::vector<std::string_view> splitLines(std::string_view text) {
			std::vector<std::string_view> lines;
			while (true) {
				auto end  = text.find('\n');
				auto line = text.substr(0, end);
				if (line.ends_with('\r')) line.remove_suffix(1);
				lines.push_back(line);
				if (end == std::string_view::npos) return lines;
				text.remove_prefix(end + 1);
			}
		}

		std::string_view trimLeft(std::string_view text) {
			auto start = text.find_first_not_of(" \t");
			return start == std::string_view::npos ? std::string_view{} : text.substr(start);
		}

		std::string_view trimRight(std::string_view text) {
			auto end = text.find_last_not_of(" \t");
			return end == std::string_view::npos ? std::string_view{} : text.substr(0, end + 1);
		}

		/// One comment line without its markers, keeping the indentation after them.
		std::string_view stripMarkers(std::string_view line) {
			line = trimLeft(line);
			for (auto marker: OPENING_MARKERS) {
				if (line.starts_with(marker)) {
					line.remove_prefix(marker.size());
					break;
				}
			}
			if (line.starts_with("*/"))
				line = {};
			else  // ` * text`, or sqlite's `** text`
				line.remove_prefix(std::min(line.find_first_not_of('*'), line.size()));
			line = trimRight(line);
			if (line.ends_with("*/")) line = trimRight(line.substr(0, line.size() - 2));
			// A rule such as `/*********` or `//////` carries no text.
			if (line.find_first_not_of("*/") == std::string_view::npos) return {};
			return line;
		}

		std::size_t utf8SequenceLength(std::string_view text, std::size_t at) {
			auto        lead   = static_cast<unsigned char>(text[at]);
			std::size_t length = 0;
			if (lead < 0x80) return 1;
			if ((lead & 0xE0U) == 0xC0U && lead >= 0xC2U)
				length = 2;
			else if ((lead & 0xF0U) == 0xE0U)
				length = 3;
			else if ((lead & 0xF8U) == 0xF0U && lead <= 0xF4U)
				length = 4;
			else
				return 0;
			if (at + length > text.size()) return 0;
			for (std::size_t k = 1; k < length; ++k)
				if ((static_cast<unsigned char>(text[at + k]) & 0xC0U) != 0x80U) return 0;
			return length;
		}

		/// `text` with every byte that is not part of a valid UTF-8 sequence replaced by `?`.
		std::string validUtf8(std::string_view text) {
			std::string result;
			result.reserve(text.size());
			for (std::size_t at = 0; at < text.size();) {
				auto length = utf8SequenceLength(text, at);
				if (length == 0) {
					result += '?';
					++at;
				} else {
					result.append(text.substr(at, length));
					at += length;
				}
			}
			return result;
		}

		bool startsWithAny(std::string_view text, std::span<const std::string_view> markers) {
			return std::ranges::any_of(markers, [&](auto marker) {
				return text.starts_with(marker);
			});
		}

		bool isBlank(std::string_view line) { return trimLeft(line).empty(); }

		/// One past the last line of the block comment opening on `lines[begin]`, or 0 if unclosed.
		std::size_t blockEnd(const std::vector<std::string_view>& lines, std::size_t begin) {
			if (trimLeft(lines[begin]).substr(2).contains("*/")) return begin + 1;
			for (auto k = begin + 1; k < lines.size(); ++k)
				if (lines[k].contains("*/")) return k + 1;
			return 0;
		}

		SourceComment comment(
			const std::vector<std::string_view>& lines, std::size_t begin, std::size_t end
		) {
			std::string text;
			for (auto k = begin; k < end; ++k) {
				text.append(lines[k]);
				text += '\n';
			}
			return { .text = cleanDocComment(text), .line = begin + 1 };
		}

	}

	std::string cleanDocComment(std::string_view raw) {
		std::vector<std::string_view> lines;
		for (auto line: splitLines(raw)) lines.push_back(stripMarkers(line));

		auto indent = std::numeric_limits<std::size_t>::max();
		for (auto line: lines)
			if (!line.empty()) indent = std::min(indent, line.find_first_not_of(" \t"));

		auto        first = std::ranges::find_if(lines, [](auto line) { return !line.empty(); });
		auto        last  = std::ranges::find_if(lines.rbegin(), lines.rend(), [](auto line) {
                        return !line.empty();
                    }).base();
		std::string text;
		for (auto it = first; it < last; ++it) {
			if (it != first) text += '\n';
			// The first line starts right after the opening marker, whatever the others' indent.
			if (!it->empty()) text += it == first ? trimLeft(*it) : it->substr(indent);
		}
		return validUtf8(text);
	}

	SourceComment sourceDocComment(std::string_view source, SourceSpan span, bool plain) {
		auto lines = splitLines(source);
		if (span.first_line == 0 || span.last_line < span.first_line
		    || span.last_line > lines.size())
			return {};
		auto line_comment = [&](std::string_view line) {
			line = trimLeft(line);
			return plain ? line.starts_with("//")
			             : line.starts_with("///") || line.starts_with("//!");
		};
		// A plain comment of one word (`/* implemented */`) is a note, not documentation.
		auto documents = [](const SourceComment& found, bool marked) {
			return marked || found.text.find_first_of(" \t\n") != std::string::npos;
		};

		// After the declaration, on its last line.
		auto last = lines[span.last_line - 1];
		auto rest
			= span.end_column < last.size() ? last.substr(span.end_column) : std::string_view{};
		if (auto at = rest.find_first_not_of(" \t;,"); at != std::string_view::npos) {
			rest              = rest.substr(at);
			const bool marked = startsWithAny(rest, TRAILING_MARKERS);
			if (marked || (plain && (rest.starts_with("/*") || rest.starts_with("//")))) {
				std::string text{ rest };
				if (rest.starts_with("/*") && !rest.substr(2).contains("*/"))
					for (auto k = span.last_line; k < lines.size(); ++k) {
						text += '\n';
						text.append(lines[k]);
						if (lines[k].contains("*/")) break;
					}
				SourceComment found{ .text = cleanDocComment(text), .line = span.last_line };
				if (documents(found, marked)) return found;
			}
		}

		// Ending on the line right above it.
		if (span.first_line >= 2) {
			const std::size_t end   = span.first_line - 1;  // One past the comment's last line.
			std::size_t       begin = end - 1;
			if (line_comment(lines[begin])) {
				while (begin > 0 && line_comment(lines[begin - 1])) --begin;
				auto found = comment(lines, begin, end);
				if (documents(found, startsWithAny(trimLeft(lines[begin]), DOC_MARKERS)))
					return found;
			} else if (trimRight(lines[begin]).ends_with("*/")) {
				while (begin > 0 && !lines[begin].contains("/*")) --begin;
				auto       opening = trimLeft(lines[begin]);
				const bool marked  = startsWithAny(opening, DOC_MARKERS);
				if (opening.starts_with("/*") && (plain || marked)) {
					auto found = comment(lines, begin, end);
					if (documents(found, marked)) return found;
				}
			}
		}

		// Starting on the line right below it, and followed by a blank line.
		if (plain && span.last_line < lines.size()) {
			const std::size_t begin = span.last_line;
			auto              below = trimLeft(lines[begin]);
			if (startsWithAny(below, DOC_MARKERS)) return {};  // It documents what follows.
			std::size_t end = 0;
			if (below.starts_with("/*"))
				end = blockEnd(lines, begin);
			else if (below.starts_with("//")) {
				end = begin + 1;
				while (end < lines.size() && line_comment(lines[end])) ++end;
			}
			if (end != 0 && (end == lines.size() || isBlank(lines[end]))) {
				auto found = comment(lines, begin, end);
				if (documents(found, false)) return found;
			}
		}
		return {};
	}

}
