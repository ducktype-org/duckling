// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "expr_lowering.hpp"
#include "mir_builders.hpp"

#include <helios/hout/elements/stmt.hpp>
#include <mir/mir_structure/mir_local_ref.hpp>
#include <mir/mir_structure/mir_structure.hpp>

#include <functional>
#include <vector>

namespace compiler::mir {
	namespace hc = helios::code;

	/**
	 * @brief Represents result of statement lowering, which is
	 * a BlockBuilderRef that is the beginning of the lowered statement.
	 */
	struct StmtLowerRes final {
		BlockBuilderRef begin;
	};

	/**
	 * @brief Lowers statement.
	 *
	 * @param stmt
	 * @param continuation Block that should be executed after this statement.
	 * @param function Function that we are lowering this statement in.
	 * @param parent_scope Scope of the parent of this Statement.
	 * @param targets
	 * @return StmtLowerRes
	 */
	StmtLowerRes lowerStmt(
		const hc::Stmt&    stmt,
		BlockBuilderRef    continuation,
		FunctionBuilder&   function,
		ScopeRef           parent_scope,
		ControlFlowTargets targets
	);

	/**
	 * @brief Lowers code-block, by lowering all statements in the block.
	 *
	 * @param code_block
	 * @param continuation Block that should be executed after this code block.
	 * @param function Function that we are lowering this code block in.
	 * @param targets
	 * @return StmtLowerRes
	 */
	StmtLowerRes lowerCodeBlock(
		const hc::CodeBlock&      code_block,
		BlockBuilderRef           continuation,
		FunctionBuilder&          function,
		ScopeRef                  parent_scope,
		const ControlFlowTargets& targets
	);

	/**
	 * @brief Lowers code-block, followed by a tail that is still in the scope of its locals,
	 * e.g. the value of a block expression.
	 *
	 * @param lower_tail Lowers the tail and returns its entry block, which the statements
	 * continue to. It runs with the locals of the block already visible.
	 */
	StmtLowerRes lowerCodeBlock(
		const hc::CodeBlock&                    code_block,
		const std::function<BlockBuilderRef()>& lower_tail,
		FunctionBuilder&                        function,
		ScopeRef                                parent_scope,
		const ControlFlowTargets&               targets
	);

	// @TODO: #1333 StmtExprBoolJmpVisitor for jumping code
}
