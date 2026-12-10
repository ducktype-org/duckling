// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file config.hpp
 * @brief Configuration for the Duckling source formatter.
 */
#pragma once

#include <base/collections/optional.hpp>
#include <base/types/ints.hpp>

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <functional>
#include <string_view>
#include <system_error>

namespace formatter {

	/**
	 * @brief Whether indentation is rendered with tab characters or spaces.
	 */
	enum class IndentStyle {
		Tab,
		Space,
	};

	/**
	 * @brief User-configurable formatter options.
	 *
	 * Defaults are chosen to match the prevailing style of the existing Duckling
	 * sources (tab indentation, operators surrounded by spaces).
	 */
	struct FormatConfig final {
		/** Indent with tabs or spaces. */
		IndentStyle indent_style = IndentStyle::Tab;

		/**
		 * Visual columns per indentation level: the number of spaces rendered when
		 * indent_style == Space, and the width a tab counts for against max_line_length.
		 */
		u32 indent_width = 4;

		/**
		 * Soft target for line length. Over-long breakable constructs wrap: bracket groups
		 * with top-level commas explode one element per line, expressions break at method-chain
		 * dots or binary operators, and line comments re-flow onto continuation `#` lines.
		 * Unbreakable content (e.g. a single long literal) may still exceed the limit.
		 */
		u32 max_line_length = 100;

		/**
		 * Maximum number of consecutive empty lines kept between statements. Empty lines in the
		 * source are preserved up to this limit; any beyond it are removed. 0 removes them all.
		 */
		u32 max_empty_lines = 2;

		/** Whether binary operators are surrounded by spaces (e.g. `a + b` vs `a+b`). */
		bool space_around_operators = true;

		/**
		 * @brief Returns the built-in default configuration.
		 */
		[[nodiscard]]
		static FormatConfig defaults() {
			return {};
		}

		/**
		 * @brief Builds a configuration from a JSON object.
		 *
		 * Unknown keys are ignored; missing keys keep their default value.
		 * Recognized keys:
		 *   - "indentStyle": "tab" | "space"
		 *   - "indentWidth": u32
		 *   - "maxLineLength": u32
		 *   - "maxEmptyLines": u32
		 *   - "spaceAroundOperators": bool
		 *
		 * @throws nlohmann::json::exception if a present key has the wrong type, or if
		 *         "indentStyle" is neither "tab" nor "space".
		 */
		[[nodiscard]]
		static FormatConfig fromJson(const nlohmann::json& json);
	};

	/** Name of the configuration file `duckfmt` looks for when none is given with `--config`. */
	inline constexpr std::string_view DEFAULT_CONFIG_FILE_NAME = "duckfmt_config.json";

	/**
	 * @brief Called by `findConfigFile` for a path it could not inspect.
	 *
	 * Gets the path and the reason. The walk goes on after it returns.
	 */
	using ConfigLookupErrorHandler
		= std::function<void(const std::filesystem::path& path, const std::error_code& error)>;

	/**
	 * @brief Finds the configuration file that applies to @p start_dir.
	 *
	 * Looks for a regular file named `DEFAULT_CONFIG_FILE_NAME` in @p start_dir, then in each
	 * parent directory up to the filesystem root. The nearest file wins. A relative @p start_dir
	 * is resolved against the current directory.
	 *
	 * A missing file is not an error. Any other failure to inspect a candidate (e.g. a directory
	 * without search permission) is passed to @p on_error, and that directory is skipped. A
	 * @p start_dir that cannot be made absolute is passed to @p on_error too, and nothing is
	 * found.
	 *
	 * @return The path of the file found, or an empty optional when no directory holds one.
	 */
	[[nodiscard]]
	base::Optional<std::filesystem::path> findConfigFile(
		const std::filesystem::path& start_dir, const ConfigLookupErrorHandler& on_error
	);
}
