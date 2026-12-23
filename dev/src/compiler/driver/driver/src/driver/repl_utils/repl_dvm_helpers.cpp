// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "repl_dvm_helpers.hpp"

#include <backends/dvm/incremental_dvm_code_builder.hpp>
#include <driver_private/backend_operations/compile_dvm.hpp>
#include <driver_private/lir_unit_with_name.hpp>
#include <driver_private/operations.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/module_tree/queries.hpp>
#include <frontend/packages/standard_packages.hpp>
#include <lir/lir_lowering/lir_lowering.hpp>
#include <lir/lir_structure/lir_structure.hpp>
#include <mir/mir_lowering/mir_queries.hpp>

#include <base/extend_cpp/variant_match.hpp>
#include <base/extend_cpp/vector_utils.hpp>
#include <base/str/str_utils.hpp>

#include <logger/logger.hpp>
#include <string_id/string_id.hpp>

#include <vm/api/vm.hpp>
#include <vm/bytecode/bytecode.hpp>

#include <functional>
#include <sstream>
#include <variant>
#include <vector>

namespace compiler::repl {
	// Platform portability check: DVM assumes bool is 1 byte (stored as i8).
	// float and double sizes are already validated in base/types/floats.hpp.
	static_assert(sizeof(bool) == 1, "bool must be 1 byte for DVM compatibility");

	std::expected<vm::code::CodeCollection, std::string> compileHOUTUnitToDVMCode(
		query::Context&                        ctx,
		const helios::HOUTUnit&                hout_unit,
		std::string_view                       module_name,
		backend_vm::IncrementalDVMCodeBuilder& lowering_context
	) {
		auto active_ctx = lowering_context.getActiveContext();
		CORE_ASSERT(
			active_ctx.has_value() && active_ctx.value().get() == &ctx,
			"IncrementalDVMCodeBuilder's active query context must match the ctx parameter "
			"passed to compileHOUTUnitToDVMCode()"
		);

		for (const auto& hout_func: hout_unit.functions) {
			CORE_DEV_LOG(
				REPL,
				"HOUT function: ",
				hout_func->declaration->original_name.strView(),
				" (SymID: ",
				hout_func->declaration->original_symbol.queryUnstablePerfectHash(),
				")\n"
			);
		}

		auto module_unique_name = base::StrID(std::string(module_name.data(), module_name.size()));
		CORE_DEV_LOG(REPL, "Using module name: ", module_unique_name.strView(), "\n");

		auto lir_data_qr = driver::compileHOUTUnitToLIRModuleData(
			ctx, hout_unit, module_unique_name, module_unique_name
		);
		if (lir_data_qr.hasFailed())
			return std::unexpected("Failed to compile HOUTUnit to LIRModuleData");
		auto lir_data = std::move(lir_data_qr.valueOrPanic());

		if (logger::isCategoryEnabled(logger::DevLogCategories::REPL)) {
			std::stringstream lir_unit_print;
			lir_data.lir_unit.debugPrint(lir_unit_print, Ref{ &ctx });
			CORE_DEV_LOG(REPL, "LIR unit:\n", lir_unit_print.str());
		}

		vm::code::CodeCollection new_code
		    = lowering_context.insertLIRUnitAndCollectNewlyLoweredCode(lir_data.lir_unit);

		for (const auto& func: new_code.functions)
			CORE_DEV_LOG(REPL, "Adding lowered function: ", func.name.str, "\n");

		for (const auto& type: new_code.types)
			CORE_DEV_LOG(REPL, "Adding lowered type: ", vm::code::typeName(type), "\n");

		CORE_DEV_LOG(
			REPL,
			"Batch payload sizes: types=",
			new_code.types.size(),
			", globals=",
			new_code.global_data.size(),
			", functions=",
			new_code.functions.size(),
			"\n"
		);

		CORE_DEV_LOG(REPL, "[DEBUG] new_code contents to be loaded into VM:\n");
		CORE_DEV_LOG(REPL, "  Types (", new_code.types.size(), "):\n");
		for (const auto& type: new_code.types)
			CORE_DEV_LOG(REPL, "    Type: ", vm::code::typeName(type));
		CORE_DEV_LOG(REPL, "  Globals (", new_code.global_data.size(), "):\n");
		for (const auto& global: new_code.global_data) {
			CORE_DEV_LOG(REPL, "    Global: ", global.name.str, "\n");
			if (global.ctor_name.has_value())
				CORE_DEV_LOG(REPL, "      Ctor: ", global.ctor_name->str, "\n");
			if (global.dtor_name.has_value())
				CORE_DEV_LOG(REPL, "      Dtor: ", global.dtor_name->str, "\n");
		}
		CORE_DEV_LOG(REPL, "  Functions (", new_code.functions.size(), "):\n");
		for (const auto& func: new_code.functions)
			CORE_DEV_LOG(REPL, "    Function: ", func.name.str, "\n");
		CORE_DEV_LOG(REPL, "  External C Functions (", new_code.external_c_functions.size(), "):\n");
		for (const auto& ext_func: new_code.external_c_functions)
			CORE_DEV_LOG(REPL, "    ExtCFunction: ", ext_func.name.str, "\n");

		return new_code;
	}

	std::expected<void, std::string> compileAndLoad(
		query::Context&                        ctx,
		const helios::HOUTUnit&                hout_unit,
		std::string_view                       module_name,
		vm::PID                                pid,
		backend_vm::IncrementalDVMCodeBuilder& lowering_context
	) {
		return compileHOUTUnitToDVMCode(ctx, hout_unit, module_name, lowering_context)
		    .and_then([&](const vm::code::CodeCollection& code) {
				return vm::api::loadCode(pid, code).transform_error(vm::api::errorToString);
			});
	}

	std::expected<void, std::string> preloadStandardLibrary(
		query::Context& ctx, vm::PID pid, backend_vm::IncrementalDVMCodeBuilder& lowering_context
	) {
		const auto root_modules = frontend::packages::standardLibraryRootModules(ctx);
		if (root_modules.empty()) return {};  // No standard library registered: nothing to load.

		// Collect every module reachable from the standard library package roots.
		std::vector<frontend::ModuleID>         modules;
		std::function<void(frontend::ModuleID)> collect_modules
		    = [&](frontend::ModuleID module_id) {
				  modules.push_back(module_id);
				  auto submodules = ctx.query<frontend::QuerySubmodules>(module_id);
				  for (const auto& submodule: *submodules) collect_modules(submodule.value);
			  };
		for (const auto root_module: root_modules) collect_modules(root_module);

		// Lower every module to in-memory DVM code and merge it into a single batch. Loading the
		// whole standard library at once lets the loader resolve cross-module references that a
		// per-module load would reject as unknown functions.
		vm::code::CodeCollection preload_code;
		for (const auto module_id: modules) {
			auto lir_data_qr = driver::compileModuleToLIRModuleData(ctx, module_id);
			if (lir_data_qr.hasFailed())
				return std::unexpected("Failed to compile standard library module to LIR");
			preload_code.mergeFrom(lowering_context.insertLIRUnitAndCollectNewlyLoweredCode(
				lir_data_qr.valueOrPanic().lir_unit
			));
		}

		// The REPL never goes through the DVM linker, which is the only other place declaring the
		// shared libraries the standard library needs for its `ffi object` symbols, so they are
		// declared straight on the preloaded batch.
		for (const auto& package: frontend::packages::standardLibraryPackages())
			base::appendToVector(preload_code.object_files, package.getSharedLibsAsStr());

		return vm::api::loadCode(pid, preload_code).transform_error(vm::api::errorToString);
	}

	std::expected<void, std::string> executeFunction(vm::PID pid, std::string_view func_name) {
		return vm::api::runFunction(pid, std::string(func_name), {})
		    .and_then([&](auto) { return vm::api::join(pid); })
		    .transform([](const auto&) {})
		    .transform_error(vm::api::errorToString);
	}

}  // namespace compiler::repl
