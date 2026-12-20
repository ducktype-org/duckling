// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../lir_structure/lir_structure.hpp"

#include <mir/mir_structure/mir_structure.hpp>

namespace compiler::lir {
	struct KeyOf_LowerToLIRFunction {
		CRef<mir::Function> function;

		[[nodiscard]]
		u64 queryUnstablePerfectHash() const;
	};

	using LowerToLIRFunctionResult = query::QResult<Function>;

	/**
	 * @brief Lower a MIRFunction to a LIRFunction
	 * Generates TSL types. Fails when a type layout the function needs cannot be computed (e.g. a
	 * `cptr` to a non-C-ABI type); the layout query has already reported the diagnostic.
	 *
	 * @TODO: #4419 make LIR lowering infallible (`uses_qresult = false`).
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(LowerToLIRFunction, KeyOf_LowerToLIRFunction, CRef<LowerToLIRFunctionResult>, ({}))

	/**
	 * @brief Creates a LIR function that call each function in the list (in the provided order).
	 * This was useful to create one module ctor, that calls all ctors of globals
	 * In the provided order. Same for dtors.
	 */
	Function createFunctionInvoker(
		query::Context&                    ctx,
		const std::vector<CRef<Function>>& functions,
		const base::StrID&                 mangled_name
	);
}
