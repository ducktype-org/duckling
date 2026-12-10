// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "llvm_includes/module.hpp"

#include <llvm_helpers/llvm_helpers.hpp>

LLVM_INCLUDE_BEGIN()
#include <llvm/Target/TargetMachine.h>
LLVM_INCLUDE_END()

#include <base/pointers/box.hpp>

#include <expected>
#include <filesystem>
#include <string>

namespace compiler::backend_llvm {

	/**
	 * @brief Helper class of backend_llvm::Module.
	 * Implements it is a way similar to pimpl idiom.
	 */
	struct ModuleImpl final {
		Box<llvm::Module>         module;
		MBox<llvm::TargetMachine> target_machine;

		explicit ModuleImpl(Box<llvm::Module> module);

		~ModuleImpl() = default;

		/**
		 * @brief Writes the module's current LLVM IR as text to output_file, atomically (see
		 * `fs::FileManager::writeFileAtomically`).
		 * @return Nothing on success, or a message describing why the file could not be written.
		 */
		[[nodiscard]]
		std::expected<void, std::string> dumpLLVMToFile(const std::filesystem::path& output_file
		) const;

		[[nodiscard]]
		MRef<llvm::TargetMachine> getTargetMachine() const {
			return target_machine.refMut();
		}

	private:
		Ref<llvm::TargetMachine> setTargetMachine(const std::string& target_triple);

		friend struct Module;
	};
}
