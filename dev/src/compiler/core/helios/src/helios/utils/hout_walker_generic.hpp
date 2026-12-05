// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/hout/elements.hpp>
#include <helios/hout/hout.hpp>
#include <helios/hout/visitors.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <base/collections/optional.hpp>

#include <concepts>
#include <type_traits>
#include <vector>

/**
 * @file hout_walker_generic.hpp
 * @brief Generic DFS traversal of the HOUT statement/expression tree.
 *
 * The walkers descend through every statement and into every sub-expression,
 * invoking a user-provided `Handler` for each expression they encounter.
 *
 * `Handler` is any callable that has templated operator (),
 * accepting the Expression types, like for example:
 * ```
 * template<typename T> operator()(const T& expr) {
 * if constexpr (std::same_as<std::remove_cvref_t<decltype(expr)>, code::CallExpr>) { ... }
 * }
 * ```
 *
 * A handler that returns `bool` decides, per node, whether the walker descends into the node's
 * children: `false` skips the whole subtree.
 *
 * See examples in the @hout_walkers.cpp file.
 */

namespace compiler::helios::code {
	/**
	 * @brief DFS walker over the HOUT tree. Hands every statement and every
	 * expression (in that order) to `handler`, then descends into the children, unless the
	 * handler returned `false` for that node.
	 *
	 * Derives from the panicky visitor bases so a newly added node type fails loudly
	 * until it is handled here, instead of being silently skipped.
	 *
	 * @tparam Handler callable accepting any concrete `Stmt`/`Expr` type by const ref.
	 */
	template<typename Handler>
	class HoutTreeWalker final: public HoutExprVisitorPanicky, public HoutStmtVisitorPanicky {
	public:
		explicit HoutTreeWalker(Handler& handler): handler(handler) {}

		void walk(const Expr& expr) { expr.acceptVisitor(*this); }

		void walk(const Stmt& stmt) { stmt.acceptVisitor(*this); }

		void walkBlock(const CodeBlock& block) {
			for (const auto& stmt: block.statements) walk(*stmt);
		}

	private:
		Handler& handler;

		/**
		 * @brief Hands `node` to the handler.
		 * @return Whether to descend into the children of `node`: the handler's result when it
		 * returns `bool`, otherwise always true.
		 */
		template<typename Node>
		bool enter(const Node& node) {
			if constexpr (std::same_as<std::invoke_result_t<Handler&, const Node&>, bool>) {
				return handler(node);
			} else {
				handler(node);
				return true;
			}
		}

		// --- Statements ---

		void visitReturnStmt(const ReturnStmt& s) override {
			if (!enter(s)) return;
			walk(*s.value);
		}

		void visitVoidReturnStmt(const VoidReturnStmt& s) override { enter(s); }

		void visitExprStmt(const ExprStmt& s) override {
			if (!enter(s)) return;
			walk(*s.expr);
		}

		void visitVariableStmt(const VariableStmt& s) override {
			if (!enter(s)) return;
			walk(*s.initial_value);
		}

		void visitAssignmentStmt(const AssignmentStmt& s) override {
			if (!enter(s)) return;
			walk(*s.location_expr);
			walk(*s.new_value_expr);
		}

		void visitIfStmt(const IfStmt& s) override {
			if (!enter(s)) return;
			walk(*s.condition);
			walkBlock(s.then_body);
			walkBlock(s.else_body);
		}

		void visitWhileStmt(const WhileStmt& s) override {
			if (!enter(s)) return;
			walk(*s.condition);
			walkBlock(s.body);
			if (s.step.has_value()) walk(*s.step.value());
		}

		void visitBreakStmt(const BreakStmt& s) override { enter(s); }

		void visitContinueStmt(const ContinueStmt& s) override { enter(s); }

		void visitBlockStmt(const BlockStmt& s) override {
			if (!enter(s)) return;
			walkBlock(s.body);
		}

		// --- Leaf expressions: hand to the handler, nothing to descend into. ---

		void visitLiteralUnitExpr(const LiteralUnitExpr& e) override { enter(e); }

		void visitLiteralNumericExpr(const LiteralNumericExpr& e) override { enter(e); }

		void visitLiteralBoolExpr(const LiteralBoolExpr& e) override { enter(e); }

		void visitLiteralCharExpr(const LiteralCharExpr& e) override { enter(e); }

		void visitLiteralStringExpr(const LiteralStringExpr& e) override { enter(e); }

		void visitLiteralTypeExpr(const LiteralTypeExpr& e) override { enter(e); }

		void visitIdentifierExpr(const IdentifierExpr& e) override { enter(e); }

		void visitDefaultValueExpr(const DefaultValueExpr& e) override { enter(e); }

		// --- Composite expressions: hand to the handler (pre-order), then descend. ---

		void visitReusableExpr(const ReusableExpr& e) override {
			if (!enter(e)) return;
			if (e.first_use) walk(*e.inner);
		}

		void visitBinaryOperatorExpr(const BinaryOperatorExpr& e) override {
			if (!enter(e)) return;
			walk(*e.lhs);
			walk(*e.rhs);
		}

		void visitUnaryOperatorExpr(const UnaryOperatorExpr& e) override {
			if (!enter(e)) return;
			walk(*e.expr);
		}

		void visitTernaryOperatorExpr(const TernaryOperatorExpr& e) override {
			if (!enter(e)) return;
			walk(*e.condition);
			walk(*e.if_true);
			walk(*e.if_false);
		}

		void visitChainComparisonExpr(const ChainComparisonExpr& e) override {
			if (!enter(e)) return;
			for (const auto& comparison: e.comparisons) walk(*comparison);
		}

		void visitTupleExpr(const TupleExpr& e) override {
			if (!enter(e)) return;
			for (const auto& element: e.elements) walk(*element);
		}

		void visitCreateAggregateExpr(const CreateAggregateExpr& e) override {
			if (!enter(e)) return;
			for (const auto& value: e.values) walk(*value);
			if_opt_some(e.per_element_body, body) walkBlock(*body);
		}

		void visitVariantTypeConstructorExpr(const VariantTypeConstructorExpr& e) override {
			if (!enter(e)) return;
			for (const auto& subtype: e.subtypes) walk(*subtype);
		}

		void visitFunctionTypeExpr(const FunctionTypeExpr& e) override {
			if (!enter(e)) return;
			for (const auto& parameter: e.parameters) walk(*parameter);
			walk(*e.result);
		}

		void visitOptionalTypeConstructorExpr(const OptionalTypeConstructorExpr& e) override {
			if (!enter(e)) return;
			walk(*e.value_type);
		}

		void visitVariantConstructExpr(const VariantConstructExpr& e) override {
			if (!enter(e)) return;
			walk(*e.inner);
		}

		void visitMatchExpr(const MatchExpr& e) override {
			if (!enter(e)) return;
			walk(*e.subject);
			for (const auto& match_case: e.cases) walk(*match_case.result);
		}

		void visitCallExpr(const CallExpr& e) override {
			if (!enter(e)) return;
			walk(*e.callee);
			for (const auto& argument: e.arguments) walk(*argument);
		}

		void visitAccessExpr(const AccessExpr& e) override {
			if (!enter(e)) return;
			walk(*e.base);
		}

		void visitIndexExpr(const IndexExpr& e) override {
			if (!enter(e)) return;
			walk(*e.base);
			walk(*e.index);
		}

		void visitSequenceExpr(const SequenceExpr& e) override {
			if (!enter(e)) return;
			for (const auto& expression: e.expressions) walk(*expression);
		}

		void visitRefOfExpr(const RefOfExpr& e) override {
			if (!enter(e)) return;
			walk(*e.inner);
		}

		void visitPtrOfExpr(const PtrOfExpr& e) override {
			if (!enter(e)) return;
			walk(*e.inner);
		}

		void visitDerefExpr(const DerefExpr& e) override {
			if (!enter(e)) return;
			walk(*e.inner);
		}

		void visitCastExpr(const CastExpr& e) override {
			if (!enter(e)) return;
			walk(*e.source_expr);
		}

		void visitLiftToTypeExpr(const LiftToTypeExpr& e) override {
			if (!enter(e)) return;
			walk(*e.value_expr);
		}

		void visitBlockExpr(const BlockExpr& e) override {
			if (!enter(e)) return;
			walk(*e.block);
			if_opt_some(e.tail, tail) { walk(*tail); }
		}

		void visitMoveExpr(const MoveExpr& e) override {
			if (!enter(e)) return;
			walk(*e.inner);
		}
	};

	/// Walk `expr` and all of its sub-expressions.
	template<typename Handler>
	void walkExprTree(const Expr& expr, Handler handler) {
		HoutTreeWalker<Handler> walker(handler);
		walker.walk(expr);
	}

	/// Walk `stmt` and everything reachable from it (nested blocks included).
	template<typename Handler>
	void walkStmtTree(const Stmt& stmt, Handler handler) {
		HoutTreeWalker<Handler> walker(handler);
		walker.walk(stmt);
	}

	/// Walk every statement and expression reachable from a code block.
	template<typename Handler>
	void walkCodeBlock(const CodeBlock& block, Handler handler) {
		HoutTreeWalker<Handler> walker(handler);
		walker.walkBlock(block);
	}
}

namespace compiler::helios {
	/// Walk a function body (nested blocks included). No-op for bodyless declarations.
	template<typename Handler>
	void walkFunctionTree(const HOUTFunction& fun, Handler handler) {
		if (fun.body) code::walkCodeBlock(*fun.body, std::move(handler));
	}
}
