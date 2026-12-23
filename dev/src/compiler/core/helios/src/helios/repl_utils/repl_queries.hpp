// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/variable.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/expr_stmt.hpp>
#include <frontend/pst_parser/elements/includes/basic.hpp>
#include <helios/hout/hout.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <base/collections/optional.hpp>

#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>

namespace compiler::helios::defgen {
	struct ReplInputWrapper;
}

namespace compiler::repl {
	/**
	 * @brief Build the HOUT function wrapping a single REPL/script input statement or a HOUT
	 * expression.
	 *
	 * `input.element` decides how the function body is built:
	 * - `Expression`: a single return statement of the stored HOUT expression, moved from if its
	 *   value category allows it,
	 * - `Instruction`: the PST statement recovered from its stable hash, compiled into a
	 *   unit-returning body.
	 *
	 * @param sym The symbol of the wrapper function, whose declaration is used for the result.
	 * @note This is the implementation of QueryCodeOfFun for `ReplInputWrapper` symbols, it is not
	 * meant to be called directly.
	 */
	helios::HOUTFunction getReplInputFunction(
		query::Context& ctx, helios::SymID sym, const helios::defgen::ReplInputWrapper& input
	);


	/**
	 * @brief Helpr to get the SymID of a global variable given the PST element.
	 */
	helios::SymID getVariableSymID(query::Context& ctx, pst::AccessLocked<pst::Variable> var_stmt);

	// ========================== Helios Symbols Factories ==========================

	/**
	 * @brief Get the symbol standing for the wrapper function of the instruction.
	 * @param counter Unique wrapper counter used in the mangled name.
	 */
	helios::SymID queryReplInstructionWrapperSymbol(
		query::Context& ctx, pst::AccessLocked<pst::Stmt> stmt, u64 counter
	);

	/**
	 * @brief Get the symbol standing for the wrapper function of the expression.
	 * @param counter Unique wrapper counter used in the mangled name.
	 */
	query::QResult<helios::SymID> queryReplExpressionWrapperSymbol(
		query::Context& ctx, pst::AccessLocked<pst::ExprStmt> expr_stmt, u64 counter
	);

	/**
	 * @brief Get the symbol of a wrapper function that prints `<prefix><value>\n` for the
	 * expression, through the `toString()` of its type, instead of returning the value.
	 * @param counter Unique wrapper counter used in the mangled name.
	 * @return An empty optional when there is no value to print: the expression is of type `()`,
	 * or `core` (strings and output) is not loaded.
	 */
	query::QResult<base::Optional<helios::SymID>> queryReplPrintingExpressionWrapperSymbol(
		query::Context&                  ctx,
		pst::AccessLocked<pst::ExprStmt> expr_stmt,
		u64                              counter,
		base::StrID                      prefix
	);

	/**
	 * @brief Get the symbol standing for the wrapper function of the variable initializer expression.
	 * @param counter Unique wrapper counter used in the mangled name.
	 */
	query::QResult<helios::SymID> queryReplGlobalInitializerWrapperSymbol(
		query::Context& ctx, pst::AccessLocked<pst::Variable> var_stmt, u64 counter
	);

	/**
	 * @brief Get the symbol standing for the storage of a REPL/script global variable, holding an
	 * empty (zero) value instead of the declared initial one.
	 */
	helios::SymID queryReplEmptyVariableSymbol(query::Context& ctx, helios::SymID variable_symbol);

	/**
	 * @brief Get the symbol standing for a function wrapper that returns the given HOUT
	 * expression, for evaluating it at compile time. Unlike the REPL wrappers, it has no counter:
	 * the wrapper is told apart by the ID of the wrapped expression.
	 * @param sym_name Name of the generated symbol.
	 * @param expr The expression to be returned by the wrapper, the wrapper takes its ownership.
	 */
	helios::SymID queryCompTimeExpressionWrapperSymbol(
		query::Context& ctx, base::StrID sym_name, Box<helios::code::Expr> expr
	);

}  // namespace compiler::repl
