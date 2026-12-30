// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "logger.hpp"

#include <filesystem/file.hpp>

#include <vm/api/data/execution_config.hpp>
#include <vm/bytecode/bytecode.hpp>
#include <vm/bytecode/validator/valid_program.hpp>

#include <expected>

namespace vm::loader {
	struct FatBytecodePosition final {
		base::StrID function_name;
		usize       instruction_index;
	};

	enum class MappingException {
		MissingMapping,
		NoFunction,
	};

	/**
	 * @class Loader
	 * @brief Class, that allows for loading programs in multiple forms.
	 */
	class Loader final {
		/**
		 * @brief The validated high-level (fat bytecode) representation of the program.
		 * This object is incrementally updated with new, validated code. It is initialized with the
		 * VM's built-in types.
		 */
		code::ValidProgram validated_high_program = code::ValidProgram::withBuiltins();

		/**
		 * @brief Parses a list of files and returns an intermediate program representation.
		 * @return Either the parsed `CodeCollection` on success, or a `LoaderLogger` with parsing
		 * errors on failure.
		 */
		static std::expected<code::CodeCollection, LoaderLogger> parseFiles(
			const std::vector<fs::File>& files
		);

	public:
		Loader() = default;

		/** @brief A loader for a backend with its own `code::ExtCRawTypeCheck`. */
		explicit Loader(code::ExtCRawTypeCheck ext_c_raw_type_check) {
			validated_high_program.setExtCRawTypeCheck(ext_c_raw_type_check);
		}

		/**
		 * @brief Injects new code from given file paths to the current program state.
		 */
		std::expected<void, LoaderLogger> loadAndValidate(
			const std::vector<fs::File>& file_path, api::ExecutionConfig config
		);

		/**
		 * @brief Injects new code from a given high-level code representation.
		 */
		std::expected<void, LoaderLogger> loadAndValidate(
			const code::CodeCollection& code_collection, api::ExecutionConfig config
		);

		CRef<code::ValidProgram> getHighProgram() const;

		/**
		 * @brief Parses .dbc files and returns the combined CodeCollection without validation,
		 * or a string error message on failure. Main user is the compiler driver.
		 *
		 * @return Either the parsed `CodeCollection` on success, or a string error message on
		 * failure.
		 */
		static std::expected<code::CodeCollection, std::string> parseCodeCollectionFromFiles(
			const std::vector<fs::File>& files
		);

		std::expected<base::Optional<dia::SourcePosition>, MappingException> mapCodeCollectionPositionToFilePosition(
			FatBytecodePosition position
		) const;

		/**
		 * @brief Gets the first code collection instruction that starts in the provided file line.
		 * @return Either the mapped `FatBytecodePosition` on success, or a nullopt if no such
		 * instruction exists.
		 */
		base::Optional<FatBytecodePosition> mapFileLineToCodeCollectionPosition(
			const fs::File& file, usize line
		) const;
	};
}
