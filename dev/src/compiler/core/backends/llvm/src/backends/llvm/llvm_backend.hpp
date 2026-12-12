// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "module_impl_fd.hpp"

#include <ctv/ctv_fd.hpp>
#include <lir/lir_structure/lir_structure_fd.hpp>

#include <base/collections/optional.hpp>
#include <base/pointers/box.hpp>
#include <base/types/ok_bad.hpp>

#include <query_framework/context/context_fd.hpp>
#include <string_id/string_id.hpp>

#include <expected>
#include <filesystem>
#include <string>

namespace compiler::backend_llvm {

	// Call during compiler startup, before any thread can create an LLVM target machine.
	void configureAssemblySyntax();

	enum class CompilationOutputType : std::uint8_t { Object, Assembly };

	/**
	 * @brief Encapsulates a llvm module in a way
	 * that does not require to include llvm headers.
	 */
	struct Module final {
	private:
		// this is done this way, to avoid including llvm headers here:
		Box<ModuleImpl> impl;

	public:
		Module(base::StrID module_id);

		Module(Module&&)      = default;
		Module(const Module&) = delete;


		/**
		 * @brief Creates an LLVM module from LLVM IR code given as a text input.
		 * Panics if the code is invalid.
		 *
		 * @return Module created by parsing the given IR code.
		 */
		static Module fromIRCode(std::string_view llvm_ir_code);

		/**
		 * @brief Creates an LLVM module from LLVM bitcode given as char span.
		 * Panics if the code is invalid.
		 *
		 * @return Module created by parsing the given bitcode.
		 */
		static Module fromLLVMBC(std::span<unsigned char> llvm_bc_data);

		/**
		 * @brief Creates an LLVM module from LIRUnit.
		 *
		 * @return Module created by lowering the given LIRUnit.
		 */
		static Module fromLIRUnit(
			query::Context&, const lir::LIRUnit& lir_unit, base::StrID module_id
		);

		Module(Box<ModuleImpl> impl): impl(std::move(impl)) {}

		void addFunctionToModule(query::Context&, CRef<lir::Function> lir_function);

		/**
		 * @brief Adds a global variable declaration to the LLVM module.
		 * @note It only adds the declaration of the global variable, and does not handle any
		 * initialization logic.
		 *
		 * @param lir_global The global variable to be added to the module.
		 */
		void addGlobalDeclarationToModule(const lir::LIRGlobalData& lir_global);

		/**
		 * @brief Sets the initializer of a global variable to a constant value.
		 */
		void setGlobalConstantInitializer(
			base::StrID global_name, const ctv::CompileTimeValue& constant_value
		);

		/**
		 * @brief Adds a function to the LLVM module's list of global constructors.
		 *
		 * This function registers a function as a global constructor in the LLVM module.
		 *
		 * @param ctx The query context.
		 * @param lir_function The function to be added as a global constructor.
		 */
		void addFunctionToModuleCtors(query::Context& ctx, CRef<lir::Function> lir_function);

		/**
		 * @brief Adds a function to the LLVM module's list of global destructors.
		 *
		 * This function registers a function as a global destructor in the LLVM module.
		 *
		 * @param ctx The query context.
		 * @param lir_function The function to be added as a global destructor.
		 */
		void addFunctionToModuleDtors(query::Context& ctx, CRef<lir::Function> lir_function);

		void debugPrint() const;

		/**
		 * @brief Dumps the LLVM IR to a file, replacing it atomically (see
		 * `fs::FileManager::produceFileAtomically`).
		 *
		 * @param output_file Path where the output file will be saved.
		 * @return Nothing on success, or a message describing why the file could not be written.
		 */
		[[nodiscard]]
		std::expected<void, std::string> dumpLLVMToFile(base::StrID output_file) const;

		/**
		 * @brief Dumps the LLVM IR to string.
		 */
		[[nodiscard]] std::string dumpLLVMToString() const;

		[[nodiscard]]
		base::OkBad verify() const;

		/**
		 * @brief Creates a clone of the current LLVM module.
		 *
		 * @return A new Module instance that is a copy of the current module.
		 */
		[[nodiscard]]
		Module clone() const;

		/**
		 * @brief Compile the module to binary object file or assembly file.
		 *
		 * @note This can modify the module in place: the optimization passes are run on it before
		 * emitting. Use clone() if you want to preserve the original module.
		 *
		 * The file is replaced atomically (see `fs::FileManager::produceFileAtomically`): another
		 * build reading it, e.g. a linker sharing the artifacts folder, sees the previous file or
		 * the new one, never a half-written one.
		 *
		 * @param output_file Path where the output file will be saved.
		 * @param output_type Type of the output file.
		 * @param llvm_opt_output Optional LLVM IR dump after optimization, before code generation.
		 * A dump that cannot be written is reported as a warning and does not fail the compilation.
		 * @return Nothing on success, or a message describing why the file could not be written.
		 */
		[[nodiscard]]
		std::expected<void, std::string> compile(
			const std::filesystem::path&                 output_file,
			CompilationOutputType                        output_type,
			const base::Optional<std::filesystem::path>& llvm_opt_output = {}
		);

		/**
		 * Returns the number of functions in the module.
		 * It is used for testing purposes.
		 * @param including_prototypes If false, doesn't count prototypes (function without
		 * definitions) in the result.
		 */
		[[nodiscard]]
		u64 getFunctionCount(bool including_prototypes = true) const;

		~Module();
	};
}
