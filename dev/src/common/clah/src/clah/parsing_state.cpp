// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "parsing_state.hpp"

#include "exceptions.hpp"

#include <cctype>

/**
 * Basic helper functions.
 */
namespace {
	/**
	 * Parses command line arguments from argc and argv. Assumes argv[0] is the program name.
	 * The command line arguments are assumed to be already parsed by the shell,
	 * so there are no quotes and spaces at the beginning or end of arguments.
	 */
	std::vector<std::string> fromArgcv(usize argc, const char* const* argv) {
		// Merge args with spaces between.
		std::vector<std::string> args;

		// if an argv[i] contains a white space, then it must have been added with quotes
		for (usize i = 1; i < argc; i++) {
			CORE_ASSERT(argv[i] != nullptr, "Clah received null pointer as one of argv arguments.");

			auto arg = std::string(argv[i]);

			args.push_back(arg);
		}
		return args;
	}

	/**
	 * Performs the shell-like parsing of a command line string. It splits the string by spaces, but
	 * respects quotes, which is the same parsing as a typical shell would do. The quotes are not
	 * included in the resulting arguments.
	 */
	std::vector<std::string> fromDirectString(const std::string& args) {
		std::vector<std::string> result;
		std::string              current_arg;
		bool                     in_quotes        = false;
		bool                     argument_started = false;
		for (char c: args) {
			if (c == '"') {
				argument_started = argument_started || in_quotes;
				in_quotes        = !in_quotes;
			} else if (std::isspace(static_cast<unsigned char>(c)) && not in_quotes) {
				if (argument_started) {
					result.push_back(current_arg);
					current_arg.clear();
					argument_started = false;
				}
			} else {
				current_arg += c;
				argument_started = true;
			}
		}
		if (argument_started) result.push_back(current_arg);
		return result;
	}
}

namespace clah {
	ParsingState::ParsingState(const std::string& args):
		  words(fromDirectString(args)),
		  merged_view(buildMergedView(words)),
		  result("", args) {}

	ParsingState::ParsingState(usize argc, const char* const* argv):
		  words(fromArgcv(argc, argv)),
		  merged_view(buildMergedView(words)) {
		// Check if program is invoked using "./" or by name.
		std::string program_name = argv[0];
		if (program_name.starts_with("./")) program_name = program_name.substr(2);

		result = clah::ParsingResult(program_name, merged_view.text);
	}

	ParsingState::MergedView ParsingState::buildMergedView(
		const std::vector<std::string>& arguments
	) {
		MergedView view;
		view.offsets.reserve(arguments.size());
		for (const auto& word: arguments) {
			if (!view.offsets.empty()) view.text += ' ';

			const usize begin  = view.text.size();
			const bool  quoted = word.empty() || word.contains(' ');
			if (quoted) view.text += '"';
			view.offsets.push_back({ .begin = begin, .content_begin = view.text.size() });
			view.text += word;
			if (quoted) view.text += '"';
		}
		return view;
	}

	usize ParsingState::currentArgumentStart() const {
		return isEnd() ? merged_view.text.size() : merged_view.offsets.at(current_word).begin;
	}

	const std::string& ParsingState::getMergedView() const { return merged_view.text; }

	usize ParsingState::currentPositionInMerged() const {
		if (isEnd()) return merged_view.text.empty() ? 0 : merged_view.text.size() - 1;
		return merged_view.offsets.at(current_word).content_begin + inside_word_position;
	}

	void ParsingState::parsePositional(const clah::ValueParser& parser) {
		clah::ParsedValue value = parseValueWithParser(parser);
		result.insertPositional(value);
	}

	void ParsingState::parseExtra(const clah::ValueParser& parser) {
		clah::ParsedValue value = parseValueWithParser(parser);
		result.insertExtra(value);
	}

	void ParsingState::parseParameter(const std::vector<clah::Parameter>& params) {
		CORE_ASSERT(frontChar() == '-', "parseParameter expected '-'");
		usize hyphen_count = advanceUntilInWord([](char c) { return c != '-'; });
		if (not hasFrontChar()) {
			// We reached the end of arguments while parsing the name, which means that there is no
			// name after dashes, which is invalid.
			throw clah::exceptions::ExpectedParameterIdentifier(
				currentPositionInMerged(), merged_view.text
			);
		}

		if (hyphen_count == 1)
			parseShortParameters(params);
		else
			parseLongParameter(params);
	}

	void ParsingState::parseLongParameter(const std::vector<clah::Parameter>& params) {
		std::string name       = frontWord();
		usize       name_count = advanceUntilInWord([](char c) { return c == '='; });
		name.resize(name_count);

		if (hasFrontChar() && frontChar() == '=') advanceChar();

		if (name.empty())
			throw clah::exceptions::ExpectedParameterIdentifier(
				currentPositionInMerged(), merged_view.text
			);

		const auto parameter = findParameter(params, name, NameType::LongName);
		if (!parameter) throw clah::exceptions::InvalidParameterName(name);
		parseWithParameter(*parameter.value(), name);
	}

	void ParsingState::parseShortParameters(const std::vector<clah::Parameter>& params) {
		const usize group_word = current_word;
		while (hasFrontChar() && current_word == group_word) {
			const std::string name(1, frontChar());
			if (name == "=")
				throw exceptions::ExpectedParameterIdentifier(
					currentPositionInMerged(), merged_view.text
				);

			const auto maybe_parameter = findParameter(params, name, NameType::ShortName);
			if (!maybe_parameter) throw clah::exceptions::InvalidParameterName(name);
			const CRef<clah::Parameter> parameter = maybe_parameter.value();
			advanceChar();

			if (parameter->getValueParser() == nullptr) {
				parseWithParameter(*parameter, name);
				if (result.isFlag(HELP_LONG_NAME.data())) return;
				continue;
			}

			// A value parameter ends the group: its value is the rest of the word (`-O3`, `-O=3`)
			// or, when the word ends right after the name, the next word (`-O 3`).
			if (hasFrontChar() && frontChar() == '=') advanceChar();
			parseWithParameter(*parameter, name);
			return;
		}
	}

	bool ParsingState::isEnd() const { return current_word >= words.size(); }

	bool ParsingState::hasFrontChar() const {
		return not isEnd() && inside_word_position < words.at(current_word).size();
	}

	base::Optional<CRef<clah::Parameter>> ParsingState::findParameter(
		const std::vector<clah::Parameter>& parameters,
		const std::string&                  param_name,
		NameType                            name_type
	) {
		for (const auto& parameter: parameters) {
			if (name_type == NameType::LongName) {
				if_opt_some(parameter.getLongName(), name) {
					if (name == param_name.c_str()) return &parameter;
				}
			} else {
				if_opt_some(parameter.getShortName(), name) {
					if (name == param_name[0]) return &parameter;
				}
			}
		}
		return {};
	}

	void ParsingState::parseWithParameter(const clah::Parameter& parameter, const std::string& name) {
		if (parameter.getValueParser() == nullptr) {
			// then it's a flag
			result.insertFlag(parameter);
		} else {
			// Throw if duplicated
			if (result.hasParam(parameter)) throw clah::exceptions::DuplicatedParameter(name);
			if (isEnd())
				throw clah::exceptions::ParameterRequiresValue(
					name, parameter.getValueParser()->getTypeName()
				);

			clah::ParsedValue parsed = parseValueWithParser(*parameter.getValueParser());
			result.insertParameterValue(parameter, parsed);
		}
	}

	clah::ParsedValue ParsingState::parseValueWithParser(const clah::ValueParser& parser) {
		std::string argument = frontWord();
		advanceWord();

		clah::ValueParsingResult parsed = parser.parse(argument);
		return clah::ParsedValue{ .value = parsed.value, .raw_source = parsed.raw_source };
	}

	void ParsingState::advanceChar() {
		inside_word_position++;
		if (inside_word_position >= words.at(current_word).size()) advanceWord();
	}

	void ParsingState::advanceWord() {
		current_word++;
		inside_word_position = 0;
	}

	char ParsingState::frontChar() const {
		if (not hasFrontChar()) {
			throw exceptions::ClahException(
				"Parser error: frontChar() called with no character available"
			);
		}
		return words[current_word][inside_word_position];
	}

	std::string ParsingState::frontWord() const {
		if (isEnd()) {
			throw exceptions::ClahException(
				"Parser error: frontWord() called with no more arguments"
			);
		}
		return words[current_word].substr(inside_word_position);
	}

	usize ParsingState::advanceUntilInWord(const std::function<bool(char)>& condition) {
		usize count      = 0;
		usize start_word = current_word;
		while (current_word == start_word && !condition(frontChar())) {
			advanceChar();
			count++;
		}
		return count;
	}
}
