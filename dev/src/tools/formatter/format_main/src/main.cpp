// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file main.cpp
 * @brief Entry point of `duckfmt`, the standalone Duckling source formatter.
 *
 * Reads one or more Duckling source files, re-renders each through the
 * token-based formatter and prints the result to stdout (or writes it back with
 * -i, or verifies it with -k). Without --config, each file uses the nearest
 * `duckfmt_config.json` from its own directory up, and the defaults when there is none.
 * Unlike `duckc`, this binary does not initialize the compiler driver:
 * tokenization and formatting need no query state.
 */

#include <formatter/config.hpp>
#include <formatter/formatter.hpp>

#include <base/collections/hashmap.hpp>
#include <base/except/exceptions.hpp>
#include <base/misc/int_conv.hpp>

#include <clah/clah.hpp>
#include <filesystem/file.hpp>
#include <filesystem/file_path.hpp>
#include <init/init.hpp>
#include <printer/stream_printer.hpp>
#include <token_source/source.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace {

	/**
	 * Exit codes of `duckfmt`. With several files, the highest code of any file wins.
	 */
	constexpr int EXIT_OK            = 0;  ///< Every file formatted successfully.
	constexpr int EXIT_NOT_FORMATTED = 1;  ///< A file is not formatted (check mode).
	constexpr int EXIT_ERROR         = 2;  ///< A file can't be formatted.

	/**
	 * @brief Loads the formatter configuration from @p config_path.
	 *
	 * @return The parsed configuration, or an empty optional after printing an error when the
	 *         file is missing or holds invalid JSON.
	 */
	base::Optional<formatter::FormatConfig> loadConfig(const std::string& config_path) {
		// fs::File's constructor panics on a missing path, so validate first.
		fs::FilePath config_file_path(config_path);
		if (not config_file_path.exists()) {
			std::cerr << "Error: formatter config file does not exist: " << config_path << "\n";
			return {};
		}
		auto config_content = fs::File(config_file_path).getContent();
		// As chars, not raw bytes: libc++ has no std::char_traits<std::byte> for the parser.
		const auto content_view = config_content.view().stringView();
		try {
			auto config_json = nlohmann::json::parse(content_view.begin(), content_view.end());
			return formatter::FormatConfig::fromJson(config_json);
		} catch (const nlohmann::json::exception& e) {
			std::cerr << "Error: failed to parse formatter config JSON: " << e.what() << "\n";
			return {};
		}
	}

	/**
	 * @brief Formats one source file and prints, writes back or checks the result.
	 *
	 * @param print_header Print a `==> <path> <==` line before the formatted source, so the
	 *        output of several files on stdout can be told apart.
	 * @return `EXIT_OK` on success, `EXIT_NOT_FORMATTED` when the file is not formatted in check
	 *         mode, `EXIT_ERROR` when it could not be tokenized or formatted. The reason is printed
	 *         on stderr.
	 */
	int formatOneFile(
		fs::File&                      file_to_format,
		const formatter::FormatConfig& format_config,
		const clah::ParsingResult&     options,
		bool                           print_header
	) {
		// A copy: getFilePath() returns a temporary, a view of it would dangle.
		const std::string path(file_to_format.getFilePath().strView());

		auto       source_content = file_to_format.getContent();
		const auto source_view    = source_content.view().stringView();

		auto token_source = tokenizer::makeTokenSource(file_to_format);
		// Comments must stay in the token stream, or formatting would erase them.
		if (not token_source->tokenize({ .keep_comments = true })) {
			token_source->getIntLogger()->terminalPrint(std::cerr);
			return EXIT_ERROR;
		}

		std::string formatted;
		try {
			formatted = formatter::formatTokens(token_source->getTokenData(), format_config);
		} catch (const base::Exception& e) {
			std::cerr << path << ": failed to format: " << e.what() << "\n";
			return EXIT_ERROR;
		}

		if (options.isFlag("check")) {
			if (formatted == source_view) return EXIT_OK;
			// On stderr, so `duckfmt -k` stays usable in a pipeline.
			std::cerr << path << ": not formatted\n";
			return EXIT_NOT_FORMATTED;
		}

		if (options.isFlag("in-place")) {
			file_to_format.writeToFile(formatted);
			return EXIT_OK;
		}

		if (print_header) std::cout << "==> " << path << " <==\n";
		std::cout << formatted;
		return EXIT_OK;
	}

	/**
	 * @brief Configuration of each formatted file when `--config` is not given.
	 *
	 * Every file gets the nearest `formatter::DEFAULT_CONFIG_FILE_NAME` found by
	 * `formatter::findConfigFile` from the file's own directory up, or the defaults when there is
	 * none. Each config file is loaded once, however many files share it. A path the lookup cannot
	 * inspect is reported on stderr as a warning, once per path.
	 */
	class ConfigLookup {
	public:
		/**
		 * @brief Returns the configuration that applies to @p file_path.
		 *
		 * @return The configuration, or an empty optional when the config file found for
		 *         @p file_path cannot be loaded. The reason is printed on stderr.
		 */
		base::Optional<formatter::FormatConfig> configFor(const std::string& file_path) {
			const auto found = formatter::findConfigFile(
				std::filesystem::path(file_path).parent_path(),
				[this](const std::filesystem::path& path, const std::error_code& error) {
					warnOnce(path, error);
				}
			);
			if (not found.has_value()) return formatter::FormatConfig::defaults();

			const auto config_path = found.value().string();
			if (not loaded_configs.contains(config_path))
				loaded_configs.insertOrAssign(config_path, loadConfig(config_path));
			const auto& config = loaded_configs.at(config_path);
			if (not config.has_value())
				std::cerr << file_path << ": skipped, its config file is invalid: " << config_path
						  << "\n";
			return config;
		}

	private:
		/**
		 * @brief Prints a warning that @p path could not be inspected, unless it was printed
		 *        already.
		 */
		void warnOnce(const std::filesystem::path& path, const std::error_code& error) {
			if (not reported_paths.insert(path.string()).second) return;
			std::cerr << "Warning: cannot check for a formatter config file at " << path.string()
					  << ": " << error.message() << ". Looking further up.\n";
		}

		/** Config file path -> its configuration, or empty when it failed to load. */
		base::HashMap<std::string, base::Optional<formatter::FormatConfig>> loaded_configs;
		/** Paths the lookup could not inspect, already reported on stderr. */
		std::unordered_set<std::string> reported_paths;
	};

	/**
	 * @brief Handler of `duckfmt`: formats every file given on the command line.
	 *
	 * All files are processed even when one of them fails. With `--config`, that file configures
	 * every file. Without it, each file uses the nearest `formatter::DEFAULT_CONFIG_FILE_NAME` from
	 * its own directory up, else the defaults (see `ConfigLookup`).
	 *
	 * @return The highest exit code of any file (see `EXIT_OK`, `EXIT_NOT_FORMATTED`,
	 *         `EXIT_ERROR`).
	 */
	int formatFiles(const clah::ParsingResult& options) {
		base::Optional<formatter::FormatConfig> explicit_config;
		const auto explicit_config_path = options.getValue<std::string>("config").copyValueOr("");
		if (not explicit_config_path.empty()) {
			explicit_config = loadConfig(explicit_config_path);
			if (not explicit_config.has_value()) return EXIT_ERROR;
		}
		ConfigLookup config_lookup;

		std::vector<fs::File> files_to_format;
		files_to_format.push_back(options.getPositional<fs::File>(0));
		for (usize i = 0; i < options.getExtraParameterCount(); i++)
			files_to_format.push_back(options.getExtra<fs::File>(i).value());

		const bool print_headers = files_to_format.size() > 1;
		int        exit_code     = EXIT_OK;
		// Whether a file before the current one got past its config, so a separator is due.
		bool any_file_formatted = false;
		for (auto& file_to_format: files_to_format) {
			const std::string path(file_to_format.getFilePath().strView());
			const auto        format_config
				= explicit_config.has_value() ? explicit_config : config_lookup.configFor(path);
			if (not format_config.has_value()) {
				exit_code = EXIT_ERROR;
				continue;
			}
			// A blank line between two files keeps the headers easy to spot.
			if (print_headers and any_file_formatted and not options.isFlag("check")
			    and not options.isFlag("in-place"))
				std::cout << "\n";
			any_file_formatted = true;

			const int file_exit_code
				= formatOneFile(file_to_format, format_config.value(), options, print_headers);
			exit_code = std::max(exit_code, file_exit_code);
		}
		return exit_code;
	}

	clah::Clah getClahForDuckfmt() {
		constexpr std::string_view DESCRIPTION
			= "Formats Duckling source files and prints the result to cout. With several files, "
			  "each output starts with a `==> <file> <==` line.";
		return clah::Clah("duckfmt", std::string(DESCRIPTION))
		    .addPositional(clah::FileParser::make("file"))
		    .setDefaultValueParser(clah::FileParser::make("file"))
		    .add(clah::ParamBuilder::ofValue(clah::StringParser::make("config"))
		             .addShortName('c')
		             .addLongName("config")
		             .addShortDesc(
						 "Path to a JSON formatter configuration file for every file. Default: for "
						 "each file, the nearest duckfmt_config.json from the file's directory up, "
						 "else built-in defaults."
					 )
		             .optional()
		             .build())
		    .add(clah::ParamBuilder::ofFlag()
		             .addShortName('i')
		             .addLongName("in-place")
		             .addShortDesc("Write the result back to the files instead of stdout.")
		             .build())
		    .add(clah::ParamBuilder::ofFlag()
		             .addShortName('k')
		             .addLongName("check")
		             .addShortDesc(
						 "Do not rewrite the files; report each unformatted file on stderr and "
						 "exit non-zero if any of them is not already formatted."
					 )
		             .build())
		    .setHandler(formatFiles);
	}
}

int main(int argc, const char* argv[]) {
	init::InitObject _;

	auto clah = getClahForDuckfmt();

	try {
		return clah.execute(base::safeIntConv<usize>(argc), argv);
	} catch (const base::Exception& e) {
		printer::StreamPrinter::print({
			{ "[ERROR] ", printer::Color::Red },
			{ "Formatter Exception was caught with message:\n", printer::Color::Default },
			{ e.what(), printer::Color::Default },
			{ "\nAborting\n", printer::Color::Default },
		});
		return EXIT_ERROR;
	} catch (const std::exception& e) {
		printer::StreamPrinter::print({
			{ "[ERROR] ", printer::Color::Red },
			{ "Unexpected Exception was caught with message:\n", printer::Color::Default },
			{ e.what(), printer::Color::Default },
			{ "\nAborting\n", printer::Color::Default },
		});
		return EXIT_ERROR;
	} catch (...) {
		printer::StreamPrinter::print({
			{ "[ERROR] ", printer::Color::Red },
			{ "Unexpected Exception not inheriting from std::exception was "
		      "caught.\n",
		      printer::Color::Default },
		});
		return EXIT_ERROR;
	}
}
