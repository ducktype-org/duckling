// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "stmt_lowering.hpp"

#include "expr_lowering.hpp"

#include <helios/hout/elements/stmt.hpp>
#include <helios/hout/visitors.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/utils/hout_walker_generic.hpp>
#include <mir/mir_lowering/errors.hpp>
#include <mir/mir_structure/mir_local_ref.hpp>
#include <mir/mir_structure/mir_structure.hpp>

#include <base/collections/optional.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <diagnostic/stable_position.hpp>
#include <query_framework/query_errors.hpp>

#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

namespace compiler::mir {
	static std::string_view controlFlowKeyword(hc::ControlFlowKind kind) {
		switch (kind) {
		case hc::ControlFlowKind::If:
			return "if";
		case hc::ControlFlowKind::While:
			return "while";
		case hc::ControlFlowKind::For:
			return "for";
		case hc::ControlFlowKind::Block:
			return "block";
		case hc::ControlFlowKind::COUNT:
			CORE_UNREACHABLE();
		}
		CORE_UNREACHABLE();
	}

	static bool returnTypeMatches(const tsh::ValueType<>& given, const tsh::ValueType<>& expected) {
		return given.getType() == expected.getType() && given.getRefKind() == expected.getRefKind();
	}

	/**
	 * @brief Visitor that implements actual logic of lowering statements.
	 * @note The result of the visitor is stored in out member.
	 */
	struct StmtBlockVisitor: public hc::HoutStmtVisitor {
		BlockBuilderRef continuation;

		FunctionBuilder& function;

		/**
		 * Scope of the parent.
		 */
		ScopeRef parent_scope;

		// Stack of enclosing break/continue targets, with the innermost target last.
		// Searched in reverse to select the nearest matching construct.
		ControlFlowTargets targets;

		StmtBlockVisitor(
			BlockBuilderRef    continuation,
			FunctionBuilder&   function,
			ScopeRef           parent_scope,
			ControlFlowTargets targets
		):
			  continuation(continuation),
			  function(function),
			  parent_scope(parent_scope),
			  targets(std::move(targets)) {}

		base::Optional<StmtLowerRes> out;

		void output(const StmtLowerRes& value) {
			CORE_ASSERT(this->out.empty(), "Output already set.");
			this->out.emplace(value);
		}

		[[nodiscard]] const ControlFlowTarget* findTarget(
			const hc::ControlFlowTargetSelector& selector
		) const {
			for (const auto& target: targets | std::views::reverse) {
				variant_match(selector) {
					variant_case(hc::NamedTarget, named) {
						if (target.id.has_value() && helios::name(target.id.value()) == named.name)
							return &target;
					}
					variant_case(hc::KindTarget, by_kind) {
						if (target.kind == by_kind.kind) return &target;
					}
					variant_case_novalue(hc::NearestLoop) {
						if (target.kind == hc::ControlFlowKind::While
						    || target.kind == hc::ControlFlowKind::For)
							return &target;
					}
				}
			}
			return nullptr;
		}

		[[noreturn]] void failMissingTarget(
			const hc::ControlFlowTargetSelector&       selector,
			const base::Optional<dia::StablePosition>& position,
			std::string_view                           action
		) const {
			if (position.has_value()) {
				auto& ctx = function.getContext();
				variant_match(selector) {
					variant_case_novalue(hc::NearestLoop) {
						ctx.log<NoEnclosingLoopError>(position.value(), action);
					}
					variant_case(hc::NamedTarget, named) {
						ctx.log<NoNamedControlFlowTargetError>(
							position.value(), action, named.name.strView()
						);
					}
					variant_case(hc::KindTarget, by_kind) {
						ctx.log<NoControlFlowKindTargetError>(
							position.value(), action, controlFlowKeyword(by_kind.kind)
						);
					}
				}
			}
			query::throwFailed();
		}

		[[noreturn]] void failReturnType(
			const base::Optional<dia::StablePosition>& position, const std::string& given_type
		) const {
			if (position.has_value())
				function.getContext().log<ReturnTypeMismatchError>(
					position.value(),
					given_type,
					function.getResultType().sourceTypeName(function.getContext())
				);
			query::throwFailed();
		}

		void visitReturnStmt(const hc::ReturnStmt& stmt) override {
			const auto value_type = stmt.value->expression_type.getValueType();
			if (!returnTypeMatches(value_type, function.getResultType()))
				failReturnType(stmt.getPosition(), value_type.sourceTypeName(function.getContext()));

			auto return_block = function.newBlock("return");
			auto return_scope = function.newScope(parent_scope);

			auto retrieve_value = return_block->addHole();

			// lower expr:
			auto expr_res = lowerExpr(*stmt.value, return_block, function, return_scope, targets);

			auto possible_result = expr_res.getResultIfStored();

			if (possible_result.has_value() and !possible_result->isLocal()) {
				// Value is ready to return.
				retrieve_value.fillNop(return_scope);

			} else {
				// we need to store the result of the expression
				// in additional variable, so it doesn't get destroyed.

				// Retrieve type: if res is value It is local, otherwise only last instruction is
				// stored.
				auto res_type = possible_result.has_value() ? possible_result->get<MIRPlace>().type
				                                            : expr_res.getResultType();

				auto return_value = function.addReturnTmp(res_type);
				expr_res.storeResultInGivenPlace(
					MIRPlace(return_value), retrieve_value, {}, return_scope, {}
				);

				possible_result = return_value;
			}

			return_block->setTerminator(Instruction(
				Operation::ReturnValue,
				{},
				{ possible_result.value() },
				{},
				return_scope,
				{},
				{ stmt.getPosition() }
			));

			output({ expr_res.begin });
		}

		void visitVoidReturnStmt(const hc::VoidReturnStmt& stmt) override {
			const auto unit = tsh::ValueType<>::direct(tsh::getUnitType());
			if (!returnTypeMatches(unit, function.getResultType()))
				failReturnType(stmt.getPosition(), "()");

			auto return_block = function.newBlock("return.void");
			auto return_scope = function.newScope(parent_scope);
			return_block->setTerminator(
				{ Operation::ReturnVoid, {}, {}, {}, return_scope, {}, { stmt.getPosition() } }
			);
			output({ return_block });
		}

		void visitExprStmt(const hc::ExprStmt& stmt) override {
			auto expr_scope  = function.newScope(parent_scope);
			auto expr_result = lowerExpr(*stmt.expr, continuation, function, expr_scope, targets);

			std::ignore = expr_result.getResult(function);
			output({ expr_result.begin });
		}

		/**
		 * @brief Local helper function. Given lowered condition expression (e.g. if statement
		 * condition), return the value, a MIR branch operation should check.
		 *
		 * Fills @p hole with the instruction that stores the condition result, or with a `Nop`.
		 * - A constant or a global is returned as it is, and @p hole gets a `Nop`.
		 * - Anything else is stored in a new condition temporary, and the temporary is returned
		 * (condition result must be stored in special temporary value so we can use it after the
		 * actual condition result is destroyed).
		 */
		MIRValue lowerConditionValue(
			ExprLowerRes& condition, BlockBuilder::InstructionHole& hole, ScopeRef condition_scope
		) {
			auto stored_value = condition.getResultIfStored();
			if (stored_value.has_value() && !stored_value->isLocal()) {
				hole.fillNop(condition_scope);
				return std::move(stored_value.value());
			}

			// Condition result must be stored in special temporary value, so we can use it
			// after the actual condition result is destroyed. Create extra temporary and assign
			// to it in-place or with extra move.
			const MIRPlace condition_tmp(MIRLocalRef(function.addConditionTmp(condition_scope)));
			condition.storeResultInGivenPlace(
				condition_tmp,
				hole,
				{ flagConstruct(condition_tmp.getBase<MIRLocalRef>()) },
				condition_scope,
				{}
			);
			return condition_tmp;
		}

		void visitIfStmt(const hc::IfStmt& stmt) override {
			auto condition_scope      = function.newScope(parent_scope);
			auto condition_block      = function.newBlock("if.cond");
			auto get_condition_return = condition_block->addHole();
			auto lowered_condition
			    = lowerExpr(*stmt.condition, condition_block, function, condition_scope, targets);

			auto branch_targets = targets;
			branch_targets.push_back(
				ControlFlowTarget{
					.kind            = helios::code::ControlFlowKind::If,
					.id              = stmt.control_flow_id,
					.break_target    = continuation,
					.continue_target = lowered_condition.begin,
				}
			);

			// I'm not sure if we need these scopes,
			// maybe we could just pass parent_scope as-is.
			// But this way it for sure works.
			auto then_scope = function.newScope(parent_scope);
			auto else_scope = function.newScope(parent_scope);

			auto else_block = function.newBlock("if.else");
			else_block->setTerminator(
				Instruction{ Operation::Jump, {}, { continuation->getID() }, {}, else_scope }
			);
			auto else_body
			    = lowerCodeBlock(stmt.else_body, else_block, function, else_scope, branch_targets)
			          .begin;

			auto then_block = function.newBlock("if.then");
			then_block->setTerminator(
				Instruction{ Operation::Jump, {}, { continuation->getID() }, {}, then_scope }
			);
			auto then_body
			    = lowerCodeBlock(stmt.then_body, then_block, function, then_scope, branch_targets)
			          .begin;

			auto condition_value
			    = lowerConditionValue(lowered_condition, get_condition_return, condition_scope);

			condition_block->setTerminator(
				Instruction{
					Operation::Branch,
					{},
					{
						std::move(condition_value),
						then_body->getID(),
						else_body->getID(),
					},
					{},
					condition_scope,
					{},
					{ stmt.getPosition() },
				}
			);

			// Earlier statements may be inserted into this entry during reverse lowering.
			// Keep it separate from the condition used by continue if.
			auto entry_block = function.newBlock("if.entry");
			entry_block->setTerminator(
				{ Operation::Jump, {}, { lowered_condition.begin->getID() }, {}, parent_scope }
			);
			output({ entry_block });
		}

		void visitWhileStmt(const hc::WhileStmt& stmt) override {
			auto condition_scope = function.newScope(parent_scope);

			auto condition_continuation_block = function.newBlock("while.cond");

			auto get_condition_return = condition_continuation_block->addHole();

			auto expr_result = lowerExpr(
				*stmt.condition, condition_continuation_block, function, condition_scope, targets
			);

			auto loop_scope = function.newScope(parent_scope);

			auto loop_continuation_block = function.newBlock("while.body.end");

			loop_continuation_block->setTerminator(
				{ Operation::Jump, {}, { expr_result.begin->getID() }, {}, loop_scope }
			);

			auto continue_target = loop_continuation_block;
			if (stmt.control_flow_kind == hc::ControlFlowKind::For) {
				// The generated for step runs after the body, including on continue.
				continue_target
				    = lowerStmt(
						  *stmt.step.value(), loop_continuation_block, function, loop_scope, targets
					)
				          .begin;
			}

			auto body_targets = targets;
			body_targets.push_back(
				ControlFlowTarget{
					.kind            = stmt.control_flow_kind,
					.id              = stmt.control_flow_id,
					.break_target    = continuation,
					.continue_target = continue_target,
				}
			);
			// Statements are lowered backwards and may be inserted into their continuation
			// block. Keep the continue target separate from that mutable continuation, or
			// a continue would also execute statements following it in the loop body.
			auto body_fallthrough = function.newBlock("while.body.fallthrough");
			body_fallthrough->setTerminator(
				{ Operation::Jump, {}, { continue_target->getID() }, {}, loop_scope }
			);
			StmtLowerRes loop_body
			    = lowerCodeBlock(stmt.body, body_fallthrough, function, loop_scope, body_targets);

			auto entry_block = function.newBlock("while.entry");

			entry_block->setTerminator(
				{ Operation::Jump, {}, { expr_result.begin->getID() }, {}, parent_scope }
			);

			auto condition_value
			    = lowerConditionValue(expr_result, get_condition_return, condition_scope);

			condition_continuation_block->setTerminator(
				{
					Operation::Branch,
					{},
					{
						std::move(condition_value),
						loop_body.begin->getID(),
						continuation->getID(),
					},
					{},
					condition_scope,
					{},
					{ stmt.getPosition() },
				}
			);

			output({ entry_block });
		}

		void visitBreakStmt(const hc::BreakStmt& stmt) override {
			auto target = findTarget(stmt.target_selector);
			if (target == nullptr)
				failMissingTarget(stmt.target_selector, stmt.getPosition(), "break");

			auto break_block = function.newBlock("break");
			break_block->setTerminator(
				{
					Operation::Jump,
					{},
					{ target->break_target->getID() },
					{},
					parent_scope,
					{},
					{ stmt.getPosition() },
				}
			);
			output({ break_block });
		}

		void visitContinueStmt(const hc::ContinueStmt& stmt) override {
			auto target = findTarget(stmt.target_selector);
			if (target == nullptr)
				failMissingTarget(stmt.target_selector, stmt.getPosition(), "continue");

			auto continue_block = function.newBlock("continue");
			continue_block->setTerminator(
				{
					Operation::Jump,
					{},
					{ target->continue_target->getID() },
					{},
					parent_scope,
					{},
					{ stmt.getPosition() },
				}
			);
			output({ continue_block });
		}

		void visitVariableStmt(const hc::VariableStmt& stmt) override {
			auto local = function.getLocal(stmt.helios_symbol);
			// we set the lifetime scope of the local variable here
			// since we only know it here:
			local->setLifetimeScope(parent_scope);

			auto local_construction_hole = continuation->addHole();
			auto assignment_scope        = function.newScope(parent_scope);
			auto expr_result
			    = lowerExpr(*stmt.initial_value, continuation, function, assignment_scope, targets);

			expr_result.storeResultInGivenPlace(
				MIRPlace(local),
				local_construction_hole,
				{ flagConstruct(local) },
				assignment_scope,
				{ stmt.getPosition() }
			);
			output({ expr_result.begin });
			return;
		}

		void visitAssignmentStmt(const hc::AssignmentStmt& stmt) override {
			auto assignment_scope = function.newScope(parent_scope);

			auto target_construction_hole = continuation->addHole();

			// This is for cases like
			// a = foo(&a)
			// Where the a destructor will be inserted, but we don't know if `foo` uses `a`.
			// In that case we should make a temporary result and then assign to the output.
			// tmp = foo(&a)
			// destruct(a) <- added in the later pass
			// a = tmp
			bool destructor_in_between
			    = not stmt.location_expr->expression_type.getValueType().isTriviallyDestructible(
					function.getContext()
				);
			base::Optional<BlockBuilder::InstructionHole> second_hole;
			if (destructor_in_between) second_hole = continuation->addHole();

			auto right_result
			    = lowerExpr(*stmt.new_value_expr, continuation, function, assignment_scope, targets);

			auto left_result = lowerExpr(
				*stmt.location_expr, right_result.begin, function, assignment_scope, targets
			);

			auto left_val = left_result.getResult(function);

			CORE_ASSERT(
				left_val.isLocal() || left_val.isGlobal(),
				"Left side of assignment statement doesn't contain reference to local "
				"variable or "
				"a global variable."
			);


			variant_match(left_val.getVariant()) {
				variant_case(MIRPlace, place) {
					// Reinitialize the whole local: marks it alive again for liveness (e.g.
					// after a move-out). Only for a bare local target — a projected store (`x.p
					// = ...`, `aa[i] = ...`) writes a sub-place and does not change the
					// whole-local liveness.
					std::vector<OperationFlag> flags;
					if (place.isLocal() && place.projection_chain.empty())
						flags.push_back(flagReinit(place.getBase<MIRLocalRef>()));

					// We want to cover cases like a = a
					if (destructor_in_between) {
						auto tmp = function.addTmp(place.type, assignment_scope);
						right_result.storeResultInGivenPlace(
							MIRPlace(tmp),
							second_hole.value(),
							{ flagConstruct(tmp) },
							assignment_scope,
							{ stmt.getPosition() }
						);
						auto tmp_result = ExprLowerRes(right_result.begin, tmp);
						flags.push_back(flagMove(tmp));

						tmp_result.storeResultInGivenPlace(
							place,
							target_construction_hole,
							flags,
							assignment_scope,
							{ stmt.getPosition() }
						);
					} else {
						right_result.storeResultInGivenPlace(
							place,
							target_construction_hole,
							flags,
							assignment_scope,
							{ stmt.getPosition() }
						);
					}
					output({ left_result.begin });
				}
				variant_default { CORE_PANIC("Assignment to unsupported MIRValue kind."); }
			}
		}

		void visitBlockStmt(const hc::BlockStmt& stmt) override {
			auto block_scope  = function.newScope(parent_scope);
			auto body_targets = targets;
			// Create the continue target before lowering the body, so continue statements
			// can already refer to it. Connect it to the body's beginning afterwards.
			base::Optional<BlockBuilderRef> entry;
			auto                            body_continuation = continuation;
			if (stmt.control_flow_kind.has_value()) {
				entry = function.newBlock(
					stmt.control_flow_kind.value() == hc::ControlFlowKind::If ? "const.if.entry"
					                                                          : "block.entry"
				);
				// Body statements are lowered into their continuation. Do not allow them to
				// modify the destination of break from this block.
				body_continuation = function.newBlock("block.body.fallthrough");
				body_continuation->setTerminator(
					{ Operation::Jump, {}, { continuation->getID() }, {}, block_scope }
				);
				body_targets.push_back(
					ControlFlowTarget{
						.kind            = stmt.control_flow_kind.value(),
						.id              = stmt.control_flow_id,
						.break_target    = continuation,
						.continue_target = entry.value(),
					}
				);
			}

			auto block_body
			    = lowerCodeBlock(stmt.body, body_continuation, function, block_scope, body_targets);
			if (entry.has_value()) {
				entry.value()->setTerminator(
					{ Operation::Jump, {}, { block_body.begin->getID() }, {}, parent_scope }
				);
				// Keep the entry used by continue block free of instructions from the
				// preceding statement, which will be lowered into our returned block.
				auto outer_entry = function.newBlock("block.outer.entry");
				outer_entry->setTerminator(
					{ Operation::Jump, {}, { entry.value()->getID() }, {}, parent_scope }
				);
				output({ outer_entry });
			} else {
				output({ block_body.begin });
			}
		}
	};

	StmtLowerRes lowerStmt(
		const hc::Stmt&    stmt,
		BlockBuilderRef    continuation,
		FunctionBuilder&   function,
		ScopeRef           parent_scope,
		ControlFlowTargets targets
	) {
		StmtBlockVisitor visitor{ continuation, function, parent_scope, std::move(targets) };
		stmt.acceptVisitor(visitor);
		return visitor.out.value();
	}

	StmtLowerRes lowerCodeBlock(
		const hc::CodeBlock&      code_block,
		BlockBuilderRef           continuation,
		FunctionBuilder&          function,
		ScopeRef                  parent_scope,
		const ControlFlowTargets& targets
	) {
		return lowerCodeBlock(
			code_block, [continuation] { return continuation; }, function, parent_scope, targets
		);
	}

	StmtLowerRes lowerCodeBlock(
		const hc::CodeBlock&                    code_block,
		const std::function<BlockBuilderRef()>& lower_tail,
		FunctionBuilder&                        function,
		ScopeRef                                parent_scope,
		const ControlFlowTargets&               targets
	) {
		auto frame   = function.openLocalFrame();
		auto declare = [&function]<typename Node>(const Node& node) {
			if constexpr (std::same_as<Node, hc::VariableStmt>)
				function.addLocal(node.helios_symbol);
			return false;
		};
		hc::HoutTreeWalker(declare).walkBlock(code_block);

		auto         continuation = lower_tail();
		StmtLowerRes last_result{ continuation };

		for (auto& stmt: code_block.statements | std::views::reverse) {
			last_result  = lowerStmt(*stmt, continuation, function, parent_scope, targets);
			continuation = last_result.begin;
		}

		return last_result;
	}
}
