// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/misc/shared_view.hpp>

#include <diagnostic/location.hpp>
#include <diagnostic/logger.hpp>
#include <diagnostic/stable_position.hpp>
#include <filesystem/encoding.hpp>
#include <filesystem/file.hpp>
#include <lang_definitions/key_spec_op.hpp>
#include <lexer/char.hpp>
#include <lexer/lex_options.hpp>
#include <lexer/token.hpp>
#include <token_source/forward.hpp>  // IWYU pragma: keep

#include <set>

namespace tokenizer {
	/**
	 * @brief Class managing source file data access and token metadata
	 *
	 * In normal usage it is created using makeTokenSource, then built using the tokenize() method
	 * which: decodes, splits into lines then lexes. After that the data is ready to be used.
	 *
	 */
	class TokenSource final {
	private:
		dia::Logger                            int_log;
		base::Box<dia::Location>               location;
		base::Optional<const base::SharedView> content;
		base::Optional<const lexer::CharArray> decoded;
		base::Optional<const lexer::TokenData> token_data;

		/**
		 * @brief Stores line bounds (first character of the line, character after last character)
		 * in file.
		 */
		std::vector<std::pair<usize, usize>> lines;
		/**
		 * @brief Stores pairs (Character index, line number) that represent beginnings of lines .
		 *
		 * Used for quick mapping (character index -> line).
		 */
		std::set<std::pair<usize, usize>> line_begins;

		/**
		 * @brief Construct a new TokenSource from file.
		 */
		explicit TokenSource(const fs::File&);

		/**
		 * @brief Construct a new TokenSource as a macro with parent position.
		 */
		explicit TokenSource(dia::StablePosition parent, std::string_view contents);

		template<class... Ts>
		friend Box<TokenSource> makeTokenSource(Ts&&... args);

		/**
		 * Decode the content into a character array.
		 *
		 * @tparam encoding Which encoding should the function use.
		 *
		 * @return CharArray of decoded data
		 *
		 * @note We should probably stick to only decoding UTF-8 for now
		 */
		template<fs::Encoding encoding>
		lexer::CharArray internalDecode();

		/**
		 * @brief Logs an error and returns true when the content is larger than
		 * MAX_SOURCE_SIZE, so that it must not be decoded.
		 */
		bool rejectTooLargeSource();

		/**
		 * @brief Character data holding only the EOF character, used for a source that was not
		 * decoded.
		 */
		[[nodiscard]]
		lexer::CharArray eofOnlyChars() const;

	public:
		/**
		 * @brief Largest source, in bytes, that is decoded.
		 *
		 * Decoding stores 16 bytes per character, and lines and tokens come on top of that, so an
		 * unbounded source would let memory usage grow with it unchecked. A larger source is
		 * reported as an error and gets no characters and no tokens.
		 */
		static constexpr usize MAX_SOURCE_SIZE = usize{ 64 } * 1'024 * 1'024;

		TokenSource(const TokenSource&) = delete;
		TokenSource()                   = delete;

		TokenSource(TokenSource&&) = delete;

		/**
		 * @brief Compute pair (line, column) from character index.
		 */
		[[nodiscard]]
		std::pair<usize, usize> getLineColumn(usize source_pos);

		/**
		 * @brief Get line bounds (first, last + 1).
		 */
		[[nodiscard]] std::pair<usize, usize> getLine(usize line) const {
			return lines.at(line - 1);
		}

		/**
		 * @brief Returns a view containing the source characters in bounds [@p begin_char,@p
		 * end_char).
		 */
		base::RawView getCharRange(usize begin_char, usize end_char);

		/**
		 * @brief Returns views of a [) range split by lines.
		 */
		std::vector<std::pair<usize, base::RawView>> viewSplitRange(usize begin_char, usize end_char);

		[[nodiscard]]
		const base::SharedView getContent() const;
		[[nodiscard]]
		const lexer::CharArray& getChars() const;
		[[nodiscard]]
		const lexer::TokenData& getTokenData() const;
		[[nodiscard]]
		CRef<dia::Location> getLocation() const;

		Ref<dia::Logger> getIntLogger() { return &int_log; }

		[[nodiscard]]
		fs::File getFile() const;

		std::vector<std::pair<usize, usize>>& getLines() { return lines; }

		[[nodiscard]] const std::vector<std::pair<usize, usize>>& getLines() const { return lines; }

		/**
		 * @brief Decodes the content into characters. A source larger than MAX_SOURCE_SIZE is
		 * logged as an error and decodes to the EOF character only.
		 */
		template<fs::Encoding encoding = fs::Encoding::UTF8>
		void decode() {
			decoded.emplace(rejectTooLargeSource() ? eofOnlyChars() : internalDecode<encoding>());
		}

		void countLines();

		void runLexer(const lexer::LexOptions& options = {});

		/**
		 * @brief Sets token data without tokens, only with the sentinels at the start of the
		 * source. Used when the source cannot be decoded, so the token data is always available.
		 */
		void emplaceEmptyTokenData();

		/**
		 * @brief Run the whole lexer and change the keyword mode
		 * to the given one. The keyword mode is set until any subsequent
		 * call to this function, because we need the same keyword mode
		 * for tokenizing and parsing.
		 *
		 * @param options Options forwarded to the lexer.
		 * @return If tokenizing process run without errors.
		 */
		template<
			lang_def::KeywordMode keyword_mode = lang_def::KeywordMode::DucklingSource,
			fs::Encoding          encoding     = fs::Encoding::UTF8>
		bool tokenize(const lexer::LexOptions& options = {}) {
			lang_def::setKeywordMode(keyword_mode);
			decode<encoding>();
			if (int_log.hasErrors()) {
				emplaceEmptyTokenData();
				return false;
			}
			countLines();
			runLexer(options);
			return not int_log.hasErrors();
		}
	};

	template<>
	lexer::CharArray TokenSource::internalDecode<fs::UsAscii>();

	template<>
	lexer::CharArray TokenSource::internalDecode<fs::UTF8>();

	template<class... Ts>
	Box<TokenSource> makeTokenSource(Ts&&... args) {
		return Box<TokenSource>::fromPointer(new TokenSource(std::forward<Ts>(args)...));
	}
}
