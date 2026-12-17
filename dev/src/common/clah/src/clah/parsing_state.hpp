// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "parsing_result.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace clah {
	inline constexpr char             HELP_SHORT_NAME = 'h';
	inline constexpr std::string_view HELP_LONG_NAME  = "help";

	enum class NameType { EmptyName, ShortName, LongName };

	/**
	 * @brief A helper for the method clah::Clah::parse().
	 * A class containing the parsing state of the command line arguments.
	 */
	class ParsingState {
		struct ArgumentOffsets {
			usize begin;
			usize content_begin;
		};

		struct MergedView {
			std::string                  text;
			std::vector<ArgumentOffsets> offsets;
		};

		usize                    current_word         = 0;
		usize                    inside_word_position = 0;
		std::vector<std::string> words;
		MergedView               merged_view;

	public:
		ParsingResult result;  /// The result of the parsing.

		/**
		 * @brief Construct a ParsingState object from an argument string
		 * @param args Arguments to parse. Assumes the string contains only the arguments. The
		 * string should not begin with the program name.
		 */
		ParsingState(const std::string& args);

		/**
		 * @brief Construct a ParsingState object from command line arguments.
		 * Assumes argv contains the program name at the 0 index.
		 */
		ParsingState(usize argc, const char* const* argv);

		/**
		 * @brief Tries to perform parsing of a positional argument with a parser.
		 * @param parser The parser to be used.
		 */
		void parsePositional(const clah::ValueParser& parser);

		/**
		 * @brief Tires to perform parsing of an extra argument with a parser.
		 * @param parser The parser to be used.
		 */
		void parseExtra(const clah::ValueParser& parser);

		/**
		 * @brief Tries to perform parsing of a named parameter. It could be a flag or a value
		 * parameter.
		 * @param parameters All the available parameters.
		 */
		void parseParameter(const std::vector<clah::Parameter>& params);


		/**
		 * @brief The character at the current position.
		 */
		char frontChar() const;

		/**
		 * @brief The word string from the current position within the word until the end of the word.
		 */
		std::string frontWord() const;

		/**
		 * @brief The offset of the current argument in the merged view, including its opening quote.
		 */
		usize currentArgumentStart() const;

		const std::string& getMergedView() const;

		/**
		 * @brief Checks whether all arguments have been consumed.
		 */
		bool isEnd() const;

		/**
		 * @brief Advance the position by one character. If the end of the current word is reached,
		 * move to the next word.
		 */
		void advanceChar();

		/**
		 * @brief Advances the position until a character satisfying the condition is reached or the
		 * end of the word is reached.
		 */
		usize advanceUntilInWord(const std::function<bool(char)>& condition);

		/**
		 * @brief Sets the position to the beginning of the next word.
		 */
		void advanceWord();


	private:
		static MergedView buildMergedView(const std::vector<std::string>& arguments);
		usize             currentPositionInMerged() const;

		/**
		 * @brief Checks for a character at the current position in the argument.
		 */
		bool hasFrontChar() const;

		/**
		 * @brief Parses a long parameter (`--name`, `--name=value`, `--name value`).
		 * Expects the position to be right after the hyphens.
		 * @param parameters All the available parameters.
		 */
		void parseLongParameter(const std::vector<clah::Parameter>& parameters);

		/**
		 * @brief Parses a group of short parameters, e.g. `-abc`, expecting the position to be
		 * right after the hyphen. Flags are read until the first value parameter, which takes the
		 * rest of the word as its value (`-O3`, `-O=3`), or the next word if nothing is left
		 * (`-O 3`).
		 * @param parameters All the available parameters.
		 */
		void parseShortParameters(const std::vector<clah::Parameter>& parameters);

		/**
		 * @brief Finds the parameter with the given name.
		 * @param parameters All of the available parameters.
		 * @param param_name The parsed name. For a short name only the first character is used.
		 * @param name_type Type of the parsed name.
		 * @return The matching parameter, or none if there is no such parameter.
		 */
		static base::Optional<CRef<clah::Parameter>> findParameter(
			const std::vector<clah::Parameter>& parameters,
			const std::string&                  param_name,
			NameType                            name_type
		);

		/**
		 * @brief Parses the value or inserts a flag to the ParsingResult if no ValueParser provided.
		 * @param parameter The parameter with matching name.
		 * @param name The name of the parameter.
		 */
		void parseWithParameter(const clah::Parameter& parameter, const std::string& name);

		/**
		 * @brief Tries to perform parsing with a value parser. Throws an error on exception
		 * @param parser The parser to be used.
		 * @return A parsed value.
		 */
		clah::ParsedValue parseValueWithParser(const clah::ValueParser& parser);
	};
}
