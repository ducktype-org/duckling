// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <global_state/backend_options.hpp>
#include <llvm_helpers/llvm_helpers.hpp>

#include <iostream>

LLVM_INCLUDE_BEGIN()
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/CodeGen.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
LLVM_INCLUDE_END()

#include "compile_llvm.hpp"
#include "module_impl.hpp"

#include <base/except/exceptions.hpp>
#include <base/pointers/box.hpp>

#include <logger/file_failures.hpp>
#include <logger/logger.hpp>

namespace compiler::backend_llvm {
	using LLVMOptimizationLevel = global_state::BackendOptions::LLVMBackend::LLVMOptimizationLevel;

	namespace {
		/**
		 * @brief Convert our OptimizationLevel enum to LLVM's OptimizationLevel for IR generation.
		 * Os and Oz use the O2 pipeline: LLVM optimizes for size by function attributes
		 * (see addSizeAttributes), as clang does for -Os and -Oz.
		 */
		llvm::OptimizationLevel toLLVMOptLevel(const LLVMOptimizationLevel level) {
			switch (level) {
			case LLVMOptimizationLevel::O0:
				return llvm::OptimizationLevel::O0;
			case LLVMOptimizationLevel::O1:
				return llvm::OptimizationLevel::O1;
			case LLVMOptimizationLevel::O2:
				return llvm::OptimizationLevel::O2;
			case LLVMOptimizationLevel::O3:
				return llvm::OptimizationLevel::O3;
			case LLVMOptimizationLevel::Os:
			case LLVMOptimizationLevel::Oz:
				return llvm::OptimizationLevel::O2;
			}
			CORE_UNREACHABLE();
		}

		/**
		 * @brief Marks every function defined in the module `optsize` (Os) or `optsize` and
		 * `minsize` (Oz), which is what makes the passes optimize for size.
		 */
		void addSizeAttributes(llvm::Module& m, const LLVMOptimizationLevel level) {
			if (level != LLVMOptimizationLevel::Os && level != LLVMOptimizationLevel::Oz) return;

			for (auto& fun: m) {
				if (fun.isDeclaration()) continue;
				fun.addFnAttr(llvm::Attribute::OptimizeForSize);
				if (level == LLVMOptimizationLevel::Oz) fun.addFnAttr(llvm::Attribute::MinSize);
			}
		}

		/**
		 * @brief Run LLVM IR optimization passes on the module.
		 */
		void runOptimizationPasses(
			const Ref<llvm::Module>        m,
			const Ref<llvm::TargetMachine> target_machine,
			const LLVMOptimizationLevel    level
		) {
			if (level == LLVMOptimizationLevel::O0) return;  // Skip optimization for O0

			addSizeAttributes(*m, level);

			llvm::LoopAnalysisManager     loop_analysis_manager;
			llvm::FunctionAnalysisManager function_analysis_manager;
			llvm::CGSCCAnalysisManager    cgscc_analysis_manager;
			llvm::ModuleAnalysisManager   module_analysis_manager;

			llvm::PassBuilder pass_builder(target_machine.get());

			pass_builder.registerModuleAnalyses(module_analysis_manager);
			pass_builder.registerCGSCCAnalyses(cgscc_analysis_manager);
			pass_builder.registerFunctionAnalyses(function_analysis_manager);
			pass_builder.registerLoopAnalyses(loop_analysis_manager);
			pass_builder.crossRegisterProxies(
				loop_analysis_manager,
				function_analysis_manager,
				cgscc_analysis_manager,
				module_analysis_manager
			);

			llvm::ModulePassManager module_pass_manager
			    = pass_builder.buildPerModuleDefaultPipeline(toLLVMOptLevel(level));
			module_pass_manager.run(*m, module_analysis_manager);
		}

		void emitCode(
			Ref<llvm::Module>            m,
			Ref<llvm::TargetMachine>     target_machine,
			Ref<llvm::raw_pwrite_stream> output_stream,
			llvm::CodeGenFileType        file_type
		) {
			// It's the only way to emit a file with a target machine (despite the "legacy" name)
			llvm::legacy::PassManager pass;

			if (target_machine->addPassesToEmitFile(pass, *output_stream, nullptr, file_type))
				CORE_PANIC("TargetMachine can't emit a file of this type");

			pass.run(*m);
			output_stream->flush();
		}

		void emitObject(
			Ref<llvm::Module>            m,
			Ref<llvm::TargetMachine>     target_machine,
			Ref<llvm::raw_pwrite_stream> output_stream
		) {
			emitCode(m, target_machine, output_stream, llvm::CodeGenFileType::ObjectFile);
		}

		void emitAssembly(
			Ref<llvm::Module>            m,
			Ref<llvm::TargetMachine>     target_machine,
			Ref<llvm::raw_pwrite_stream> output_stream
		) {
			emitCode(m, target_machine, output_stream, llvm::CodeGenFileType::AssemblyFile);
		}
	}

	/**
	 * @brief Compiles the module to an object file or assembly file.
	 */
	std::expected<void, std::string> compileModuleToObject(
		const Ref<ModuleImpl>                        module_impl,
		const std::filesystem::path&                 output_file,
		const CompilationOutputType                  output_type,
		const base::Optional<std::filesystem::path>& llvm_opt_output
	) {
		const auto m              = module_impl->module.refMut();
		const auto target_machine = module_impl->getTargetMachine().toOpt().value();

		// Run optimization passes before code generation
		runOptimizationPasses(
			m,
			target_machine,
			global_state::getBackendOptions()->llvm_backend->llvm_optimization_level
		);

		if (llvm_opt_output.has_value()) {
			// The dump is only for the user to read, so the object is compiled without it.
			logger::reportIfFailed(
				logger::FileFailure::Warning,
				"write a debug dump",
				module_impl->dumpLLVMToFile(llvm_opt_output.value())
			);
		}

		std::error_code error_code;
		// Using raw_fd_ostream is the recommended way to write files in LLVM, as it is much more
		// efficient than using std::ofstream.
		llvm::raw_fd_ostream output_stream(output_file.native(), error_code, llvm::sys::fs::OF_None);
		if (error_code) return std::unexpected(output_file.string() + ": " + error_code.message());

		if (output_type == CompilationOutputType::Assembly)
			emitAssembly(m, target_machine, &output_stream);
		else
			emitObject(m, target_machine, &output_stream);

		output_stream.close();
		if (output_stream.has_error()) {
			auto message = output_file.string() + ": " + output_stream.error().message();
			// An error left on the stream is a fatal error when it is destroyed.
			output_stream.clear_error();
			return std::unexpected(std::move(message));
		}
		CORE_DEV_LOG(Backend, "Compiled LLVM module to the file: ", output_file.string(), "\n");
		return {};
	}
}
