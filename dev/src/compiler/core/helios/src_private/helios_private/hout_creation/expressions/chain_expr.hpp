// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/common/elements_list.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/hout/origin.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <query_framework/query_result.hpp>

namespace compiler::helios::code {
	/**
	 * @brief Converts a PST ChainExpr to a HOUT Expr.
	 */
	query::QResult<Box<code::Expr>> fromChainExpr(
		query::Context& ctx, pst::Access<pst::expr::ChainExpr> expr
	);

	query::QResult<Box<code::Expr>> fromIdentifierLiteral(
		query::Context& ctx, pst::Access<pst::expr::IdentifierLiteral> expr
	);

	/**
	 * @brief The expression that is naming @p symbol.
	 * i.e.: this is the expression that should result from just witting `the-symbol` in the source
	 * code.
	 *
	 * @note @p symbol must not be an instance member, it must be valid to use it in an expression
	 * in isolation.
	 *
	 */
	query::QResult<Box<code::Expr>> exprOfSymbol(
		query::Context&               ctx,
		SymID                         symbol,
		code::ElementOrigin           origin,
		pst::Access<pst::LangElement> element
	);
}
