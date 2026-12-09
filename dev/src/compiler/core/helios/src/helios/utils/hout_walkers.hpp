// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/hout/hout.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <base/collections/optional.hpp>
#include <base/pointers/ref.hpp>

#include <string_view>
#include <vector>

namespace compiler::helios::code {
	/**
	 * @brief Collect the symbols of every function called from `fun`.
	 *
	 * Walks the whole body and, for each `code::CallExpr` whose callee resolves to a
	 * plain identifier, records its `SymID`. Calls with a non-identifier callee
	 * (e.g. pointers to functions, lambdas) are skipped. The result is deduplicated.
	 */
	[[nodiscard]]
	std::vector<SymID> collectCalledSymbolsFromHOUT(const HOUTFunction& fun);


	/**
	 * @brief Collect the symbols of every function called from the expression tree.
	 */
	[[nodiscard]]
	std::vector<SymID> collectCalledSymbolsFromHOUT(const Expr& expr);

	/**
	 * @brief A `return`, `break` or `continue` statement whose destination is outside of the
	 * walked expression.
	 */
	struct LeavingControlFlow {
		CRef<Stmt> stmt;
		/** The keyword of the statement: `return`, `break` or `continue`. */
		std::string_view keyword;
	};

	/**
	 * @brief Find the first statement inside `expr` that jumps out of it.
	 *
	 * Every `return` jumps out. A `break` / `continue` jumps out when its target is not a loop,
	 * `if` or named block inside `expr`; the targets are matched like MIR lowering matches them.
	 */
	[[nodiscard]]
	base::Optional<LeavingControlFlow> findControlFlowLeavingExpr(const Expr& expr);

	/**
	 * @brief Find the first identifier inside `expr` that refers to one of `parameters`.
	 */
	[[nodiscard]]
	base::Optional<CRef<IdentifierExpr>> findParameterUseInExpr(
		const Expr& expr, const std::vector<SymID>& parameters
	);
}
