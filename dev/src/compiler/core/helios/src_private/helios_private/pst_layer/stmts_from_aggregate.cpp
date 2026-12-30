// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "stmts_from_aggregate.hpp"

#include <frontend/pst_parser/elements/hierarchy/declarations/top_level.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_statement.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/expand_root.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/expand.hpp>
#include <helios_private/pst_layer/macros.hpp>

#include <base/config/build_type.hpp>
#include <base/except/exceptions.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/query_errors.hpp>

namespace compiler::helios {

	// @TODO: in the future: make some base for all elements that can be used here

	StmtList<> getStmtsFromStmtAggregate(query::Context& ctx, pst::Access<pst::LangElement> elem) {
		std::vector<pst::AccessLocked<pst::Stmt>> output;

		// @TODO: dont use dynamic_cast's here, but a visitor
		if (auto code_block = elem.dynamicCast<pst::CodeBlock>()) {
			for (auto&& e: *code_block.value()) output.emplace_back(e);
		} else if (auto code_block_or_stmt = elem.dynamicCast<pst::CodeBlockOrStmt>()) {
			auto code_block_or_stmt_val = code_block_or_stmt.value();
			if (code_block_or_stmt_val->getType() == pst::CodeBlockOrStmt::Type::CodeBlock)
				for (auto&& e: *code_block_or_stmt_val->getCodeBlock().unlock(ctx))
					output.emplace_back(e);
			else
				output.emplace_back(code_block_or_stmt_val->getStmt());
		} else if (auto top_level = elem.dynamicCast<pst::TopLevel>()) {
			for (auto e: top_level.value()->getStatements()) output.emplace_back(e);
		} else if (elem->getElementKind() == pst::ElementKind::ExpandRoot) {
			CORE_PANIC(
				"`getStmtsFromStmtAggregate` called on an ExpandRoot. Its statements are spliced "
				"in "
				"place of their expand: pass the aggregate that contains the expand instead."
			);
		} else {
			IF_BUILD_TYPE_DEV({
				const auto& element = *elem;
				CORE_PANIC(
					base::strConcat(
						"Bad Duckling Element in `getStmtsFromStmtAggregate`: ",
						typeid(element).name()
					)
				);
			});
		}

		// Now expand macros in the output.

		StmtList<> output_after_macro_expansion;
		output_after_macro_expansion.reserve(output.size());

		// An expansion may itself contain expands, so its statements go through the same
		// replacement recursively.
		auto append_expanded = [&ctx, &output_after_macro_expansion](
								   this const auto& self, pst::AccessLocked<pst::Stmt> stmt
							   ) -> void {
			auto current_stmt = stmt.unlock(ctx);
			if (current_stmt->getElementKind() != pst::ElementKind::Expand) {
				output_after_macro_expansion.emplace_back(current_stmt);
				return;
			}

			auto expand_result = ctx.query<QueryMacroExpansion>(
				current_stmt.template dynamicCast<pst::Expand>().value()
			);
			// A failed expansion makes the whole statement list fail.
			auto expansion = expand_result.valueOrThrow().unlock(ctx);
			for (auto expanded_stmt: expansion->getStatements()) self(expanded_stmt);
		};

		for (auto stmt: output) append_expanded(stmt);

		return output_after_macro_expansion;
	}
}
