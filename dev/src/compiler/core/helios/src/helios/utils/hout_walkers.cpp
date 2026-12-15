// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "hout_walkers.hpp"

#include <helios/utils/get_expr_symid.hpp>
#include <helios/utils/hout_walker_generic.hpp>

#include <algorithm>
#include <unordered_set>
#include <variant>

namespace compiler::helios::code {
	namespace {
		/**
		 * @brief Builds a HOUT-tree handler that records, into `result`, the symbol of every
		 * function called by the visited nodes. Non-matching node types (statements, other
		 * expressions) are ignored.
		 */
		auto calledSymbolCollector(std::vector<SymID>& result, std::unordered_set<SymID>& visited) {
			return [&result, &visited](const auto& node) {
				auto add_to_result = [&](SymID element) {
					if (visited.insert(element).second) result.push_back(element);
				};
				using Node = std::remove_cvref_t<decltype(node)>;
				if constexpr (std::same_as<Node, CallExpr>) {
					if_opt_some(getIdentifierExprFunctionID(node.callee.ref()), callee) {
						add_to_result(callee);
					}
				} else if constexpr (std::same_as<Node, TupleExpr>) {
					// A tuple expression lowers to a call to the tuple constructor in MIR.
					add_to_result(node.tuple_ctor_symbol);
				}
			};
		}
	}

	std::vector<SymID> collectCalledSymbolsFromHOUT(const HOUTFunction& fun) {
		std::vector<SymID>        result;
		std::unordered_set<SymID> visited;
		walkFunctionTree(fun, calledSymbolCollector(result, visited));
		return result;
	}

	std::vector<SymID> collectCalledSymbolsFromHOUT(const Expr& expr) {
		std::vector<SymID>        result;
		std::unordered_set<SymID> visited;
		walkExprTree(expr, calledSymbolCollector(result, visited));
		return result;
	}

	namespace {
		/** A `break` / `continue` target opened inside the walked expression. */
		struct OpenTarget {
			ControlFlowKind       kind;
			base::Optional<SymID> id;
		};

		/**
		 * @brief Walker handler that finds the first `return`, `break` or `continue` leaving
		 * the walked tree.
		 *
		 * It keeps the stack of targets opened inside the tree. A condition (and the step of a
		 * desugared `for`) is walked before its own target is pushed, the bodies after, which is
		 * the order MIR lowering uses.
		 */
		class LeavingControlFlowFinder final {
		public:
			base::Optional<LeavingControlFlow> found;

			template<typename Node>
			bool operator()(const Node& node) {
				if (found.has_value()) return false;
				constexpr bool IS_RETURN
				    = std::same_as<Node, ReturnStmt> || std::same_as<Node, VoidReturnStmt>;
				if constexpr (IS_RETURN) {
					found.emplace(LeavingControlFlow{ &node, "return" });
				} else if constexpr (std::same_as<Node, BreakStmt>) {
					if (!hasTarget(node.target_selector))
						found.emplace(LeavingControlFlow{ &node, "break" });
				} else if constexpr (std::same_as<Node, ContinueStmt>) {
					if (!hasTarget(node.target_selector))
						found.emplace(LeavingControlFlow{ &node, "continue" });
				} else if constexpr (std::same_as<Node, IfStmt>) {
					walk(*node.condition);
					withTarget({ ControlFlowKind::If, node.control_flow_id }, [&] {
						walkBlock(node.then_body);
						walkBlock(node.else_body);
					});
				} else if constexpr (std::same_as<Node, WhileStmt>) {
					walk(*node.condition);
					if_opt_some(node.step, step) walk(*step);
					withTarget({ node.control_flow_kind, node.control_flow_id }, [&] {
						walkBlock(node.body);
					});
				} else if constexpr (std::same_as<Node, BlockStmt>) {
					match_optional(node.control_flow_kind) {
						opt_some(kind) {
							withTarget({ kind, node.control_flow_id }, [&] {
								walkBlock(node.body);
							});
						}
						opt_none { walkBlock(node.body); }
					}
				} else {
					// Everything else is walked by the generic walker.
					return true;
				}
				return false;
			}

		private:
			std::vector<OpenTarget> targets;

			void walk(const auto& node) { HoutTreeWalker(*this).walk(node); }

			void walkBlock(const CodeBlock& block) { HoutTreeWalker(*this).walkBlock(block); }

			void withTarget(OpenTarget target, const auto& body) {
				targets.push_back(target);
				body();
				targets.pop_back();
			}

			[[nodiscard]] bool hasTarget(const ControlFlowTargetSelector& selector) const {
				return std::ranges::any_of(targets, [&](const OpenTarget& target) {
					if (const auto* named = std::get_if<NamedTarget>(&selector))
						return target.id.has_value() && name(target.id.value()) == named->name;
					if (const auto* by_kind = std::get_if<KindTarget>(&selector))
						return target.kind == by_kind->kind;
					return target.kind == ControlFlowKind::While
					    || target.kind == ControlFlowKind::For;
				});
			}
		};
	}

	base::Optional<LeavingControlFlow> findControlFlowLeavingExpr(const Expr& expr) {
		LeavingControlFlowFinder                 finder;
		HoutTreeWalker<LeavingControlFlowFinder> walker(finder);
		walker.walk(expr);
		return finder.found;
	}

	base::Optional<CRef<IdentifierExpr>> findParameterUseInExpr(
		const Expr& expr, const std::vector<SymID>& parameters
	) {
		base::Optional<CRef<IdentifierExpr>> found;
		walkExprTree(expr, [&found, &parameters](const auto& node) -> bool {
			if (found.has_value()) return false;
			if constexpr (std::same_as<std::remove_cvref_t<decltype(node)>, IdentifierExpr>) {
				if (std::ranges::contains(parameters, node.symbol)) found.emplace(&node);
			}
			return true;
		});
		return found;
	}
}
