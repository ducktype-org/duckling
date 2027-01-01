// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "helios_test_utils.hpp"

#include <frontend/module_tree/functors.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/module_tree/queries.hpp>
#include <frontend/module_tree/standard_module_tree.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_any_statement.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/round_group_expression.hpp>
#include <frontend/pst_parser/visitors/pst_visitor.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/misc/anycast.hpp>
#include <base/str/str_utils.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/entry/with_context_do.hpp>

#include <sstream>

namespace compiler::helios::test_utils {
	std::pair<frontend::ModuleID, ScopeID> getModule(const fs::File& path) {
		auto module = compiler::frontend::createModuleTreeWithRandomPackageID(path);

		auto main_file_root_scope = query::utils::withContextCompute([&](query::Context& ctx) {
			return queryRootScopeOfMainModuleFile(ctx, module);
		});

		return { module, base::anyCast<ScopeID>(main_file_root_scope) };
	}

	ScopeID getModuleScope(frontend::ModuleID module) {
		auto main_file_root_scope = query::utils::withContextCompute([&](query::Context& ctx) {
			return queryRootScopeOfMainModuleFile(ctx, module);
		});

		return base::anyCast<ScopeID>(main_file_root_scope);
	}

	SymbolList getChain(const std::string_view chain, ScopeID scope) {
		auto symbols = base::strSplit(chain, ".");

		auto computed = query::utils::withContextCompute([&](query::Context& ctx) {
			SymbolList result;
			bool       first_symbol = true;
			for (auto&& sym: symbols) {
				auto name = base::StrID(sym.c_str());

				auto lookup_qresult = first_symbol
				                        ? HInterface::ofScopeWithParents(scope).lookup(
											  ctx, name, { .with_wildcards = true }
										  )
				                        : HInterface::ofSymbol(ctx, result.back())
				                              .lookup(ctx, name, { .with_wildcards = false });

				CRef<LookupResult> symbol = &lookup_qresult->valueOrThrow();
				CORE_ASSERT(symbol->isSingle(), "Expected single symbol in chain lookup");

				result.pushBack(symbol->uniqueLeaf());
				first_symbol = false;
			}
			return result;
		});

		return base::anyCast<SymbolList>(computed);
	}

	ctv::CompileTimeValue getConstValue(const std::string_view chain, ScopeID scope) {
		return query::entryPoint<QueryConstValueOf>(getChain(chain, scope).back()).valueOrThrow();
	}

	tsh::SymbolType getSymbolTypeOf(const std::string_view chain, ScopeID scope) {
		return query::entryPoint<QueryTypeOfSymbol>(getChain(chain, scope).back())->valueOrThrow();
	}

	tsh::ValueType<> getValueTypeOf(const std::string_view chain, ScopeID scope) {
		return getSymbolTypeOf(chain, scope).getValueType();
	}

	tsh::AbstractType getTypeOf(const std::string_view chain, ScopeID scope) {
		return getValueTypeOf(chain, scope).getType();
	}

	tsh::ValueType<> getTypeFromDefinition(const std::string_view chain, ScopeID scope) {
		return tsh::ValueType<>::direct(
			query::entryPoint<tsh::QueryClassType>(getChain(chain, scope).back())
		);
	}

	Box<code::Expr> getExprOfConst(SymID sym) {
		struct GetHOUTExprTree final: public pst::PstVisitorPanicky {
			base::Optional<query::QResult<Box<code::Expr>>> expr_tree;

			void setExprTree(pst::AccessLocked<pst::ExprElement> expr) {
				CORE_ASSERT(!expr_tree.has_value(), "Expr tree already set");
				expr_tree.emplace(query::entryPoint<QueryHoutOfExpr>(expr)->valueOrPanic()->clone());
			}

		public:
			void visitConst(pst::Access<pst::Const> stmt) override {
				CORE_ASSERT(stmt->getValue().has_value(), "Visited Const had no declared value");
				setExprTree(stmt->getValue().value().illegalAccess().value()->getExpr());
			}
		};

		auto            pst_stmt = maybeSymbolPst(sym).value().illegalAccess().value();
		GetHOUTExprTree visitor;
		pst_stmt->acceptVisitor(visitor);

		return std::move(visitor.expr_tree.value()).valueOrThrow();
	}

	Box<code::Expr> getExprOfVariable(SymID sym) {
		struct GetHOUTExprTree final: public pst::PstVisitorPanicky {
			base::Optional<query::QResult<Box<code::Expr>>> expr_tree;

			void setExprTree(pst::AccessLocked<pst::ExprElement> expr) {
				CORE_ASSERT(!expr_tree.has_value(), "Expr tree already set");
				expr_tree.emplace(query::entryPoint<QueryHoutOfExpr>(expr)->valueOrPanic()->clone());
			}

		public:
			void visitVariable(pst::Access<pst::Variable> stmt) override {
				CORE_ASSERT(stmt->getValue().has_value(), "Visited Variable had no declared value");
				setExprTree(stmt->getValue().value().illegalAccess().value()->getExpr());
			}
		};

		auto            pst_stmt = maybeSymbolPst(sym).value().illegalAccess().value();
		GetHOUTExprTree visitor;
		pst_stmt->acceptVisitor(visitor);

		return std::move(visitor.expr_tree.value()).valueOrThrow();
	}

	ScopeID getFunctionBodyScope(SymID sym) {
		return base::anyCast<ScopeID>(
			query::utils::withContextCompute([&](query::Context& ctx) -> std::any {
				auto func_pst
			        = maybeSymbolPst(sym).value().unlock(ctx).dynamicCast<pst::Fun>().value();
				auto fun_body = func_pst->getBody().unlockIfLocked(ctx);
				return ctx.query<QueryPrimaryCodeScopeFor>(fun_body);
			})
		);
	}

	std::vector<CRef<dia::Logger>> getParseLoggersOfModuleTree(
		query::Context& ctx, frontend::ModuleID module
	) {
		std::vector<CRef<dia::Logger>> loggers;
		auto                           module_ref = frontend::getModuleRef(module);
		if (module_ref->hasMainSourceFile())
			loggers.push_back(
				frontend::getFilePST(ctx, module_ref->getMainSourceFile().unlock(ctx).getID())
					->getLogger()
			);

		if_opt_some(module_ref->tryAs<frontend::StandardModuleTreeNode>(), standard) {
			for (const auto& submodule: standard->getSubmodules().unlock(ctx)) {
				auto submodule_loggers
				    = getParseLoggersOfModuleTree(ctx, submodule.unlock(ctx).getID());
				loggers.insert(loggers.end(), submodule_loggers.begin(), submodule_loggers.end());
			}
		}
		return loggers;
	}

	void assertModuleTreeParses(query::Context& ctx, frontend::ModuleID module) {
		for (const auto& parse_logger: getParseLoggersOfModuleTree(ctx, module)) {
			if (not parse_logger->hasErrors()) continue;
			std::stringstream logged_messages;
			parse_logger->terminalPrint(logged_messages);
			CORE_PANIC(
				base::strConcat(
					"Expected the module to parse without errors, got:\n", logged_messages.str()
				)
			);
		}
	}
}
