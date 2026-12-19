// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "queries.hpp"

#include <frontend/module_tree/queries.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/namespace.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/top_level.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/specifier_block.hpp>
#include <helios/hout/elements.hpp>
#include <helios/hout/hout.hpp>
#include <helios/mangler/mangler.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/queries/global_data_queries.hpp>
#include <helios/symbols/attributes.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios/utils/hout_walkers.hpp>
#include <helios_private/errors/dia_interactive_elements.hpp>
#include <helios_private/errors/duplicated_definition.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/lookup/lookup.hpp>
#include <helios_private/pst_layer/for_all.hpp>
#include <helios_private/pst_layer/pst_parent.hpp>
#include <helios_private/scopes/scope_data.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/hashmap.hpp>
#include <base/collections/maps.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/extend_cpp/vector_utils.hpp>
#include <base/types/ok_bad.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/query_errors.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <query_framework/utils/query_failed_try.hpp>

namespace compiler::helios {

	/**
	 * @brief This function collects all used symbols from the hout unit module
	 * that should be appended to the module, for example some compiler generated symbols
	 * or template instantiations in the future.
	 *
	 * Failed queries are not rethrown, since the callers do not catch query exceptions.
	 * The failed symbol is skipped and the function returns BAD.
	 */
	base::OkBad collectReplicatedSymbols(query::Context& ctx, HOUTUnit& out_unit) {
		// We perform a DFS traversal of the HOUT Unit. We keep track of the visited functions.
		std::unordered_set<SymID> added_symbols;
		std::vector<SymID>        symbol_stack;
		base::OkBad               result = base::OK;

		for (auto f: out_unit.functions) {
			added_symbols.insert(f->declaration->original_symbol);
			symbol_stack.push_back(f->declaration->original_symbol);
		}
		for (auto g: out_unit.glob_data) {
			added_symbols.insert(g->helios_symbol);
			symbol_stack.push_back(g->helios_symbol);
		}

		while (not symbol_stack.empty()) {
			auto current_sym = symbol_stack.back();
			symbol_stack.pop_back();

			auto qresult = ctx.query<QueryDirectUsedSymbols>(current_sym);
			if (qresult->hasFailed()) {
				result = base::BAD;
				continue;
			}
			auto& used_symbols = qresult->valueOrPanic();

			for (auto used_fun: used_symbols.used_functions) {
				if (added_symbols.contains(used_fun)) continue;
				if (emissionPolicy(used_fun) != EmissionPolicy::Replicated) continue;

				added_symbols.insert(used_fun);
				if (implementsQueryCodeOfFun(used_fun)) {
					const auto& code = ctx.query<QueryCodeOfFun>(used_fun);
					if (code->hasFailed()) {
						result = base::BAD;
						continue;
					}
					out_unit.functions.emplace_back(&code->valueOrPanic());
				}
				symbol_stack.push_back(used_fun);
			}
			for (auto used_global: used_symbols.used_globals) {
				if (added_symbols.contains(used_global)) continue;
				if (emissionPolicy(used_global) != EmissionPolicy::Replicated) continue;

				added_symbols.insert(used_global);
				const auto& global_data = ctx.query<QueryHOUTGlobalData>(used_global);
				if (global_data->hasFailed()) {
					result = base::BAD;
					continue;
				}
				out_unit.glob_data.emplace_back(&global_data->valueOrPanic());
				symbol_stack.push_back(used_global);
			}
		}
		return result;
	}

	struct IMPLEMENT_QUERY(QueryModuleHOUT, query::QResult<HOUTUnit>) {
		/**
		 * Helper struct used for accumulating the getScopesInModule output.
		 */
		struct GetScopesOutput final {
			std::vector<ScopeID> scopes;
			bool                 failed = false;
		};

		static auto getScopes(Context& ctx, frontend::FileID file, Ref<GetScopesOutput> out) {
			auto file_pst      = getFilePST(ctx, file);
			auto root_unlocked = file_pst->getRootElement().unlock(ctx);
			if (file_pst->hasErrors()) out->failed = true;

			auto grab_scopes_function = [&ctx, &out](pst::Access<pst::LangElement> element) {
				// handling lambdas, templates, etc. might be much more tricky and
				// require a different approach
				if (getScopeKind(ctx, element) == ElementScopeKind::Standard)
					out->scopes.emplace_back(ctx.query<QueryPrimaryCodeScopeFor>(element));
			};

			auto cutoff_function = [](pst::Access<pst::LangElement> element) {
				auto kind = element->getElementKind();
				if (kind == pst::ElementKind::TemplateStmt) {
					// we want to skip template bodies, since
					// they don't compile directly
					return true;
				}
				if (kind == pst::ElementKind::Import or kind == pst::ElementKind::Using) {
					// @TODO: #3927 more cases might be added here in the future
					// note that we shouldn't skip expressions, as they will be important once we
					// have lambdas.

					// We skip elements that cannot contain
					// any symbols that QueryModuleHOUT should compile directly.
					return true;
				}
				return false;
			};

			auto for_all_ok = pstForAll(ctx, root_unlocked, grab_scopes_function, cutoff_function);
			if (for_all_ok.status().isBad()) {
				// if the pstForAll failed, we mark the whole query as failed, but we still return
				// the scopes that we managed to obtain.
				out->failed = true;
			}
		}

		/**
		 * @brief Reports every statement in `statements` that can only run inside a function
		 * body: expression statements, `return`/`break`/`continue`, `if`, `while` and `for`.
		 * Nothing would ever execute them at module level, so they are errors there. Namespace
		 * and specifier block bodies are module level too, so they are checked recursively.
		 *
		 * @return `true` if at least one such statement was found.
		 */
		static bool reportStatementsOutsideFunctions(Context& ctx, auto&& statements) {
			bool found = false;
			for (pst::AccessLocked<pst::Stmt> stmt_locked: statements) {
				// A null statement is a parse error that the PST has already reported.
				auto stmt_opt = stmt_locked.unlockOpt(ctx);
				if (stmt_opt.empty()) continue;
				auto stmt = stmt_opt.value();

				switch (stmt->getElementKind()) {
				case pst::ElementKind::ExprStmt:
				case pst::ElementKind::Action:
				case pst::ElementKind::If:
				case pst::ElementKind::While:
				case pst::ElementKind::For:
					ctx.log<StatementOutsideFunctionError>(stmt->getStablePosition());
					found = true;
					break;
				case pst::ElementKind::Namespace: {
					auto body
					    = stmt.dynamicCast<pst::Namespace>().value()->getBody().unlockOpt(ctx);
					if (body.has_value())
						found |= reportStatementsOutsideFunctions(ctx, *body.value());
					break;
				}
				case pst::ElementKind::SpecifierBlock: {
					auto specifier_block = stmt.dynamicCast<pst::SpecifierBlock>().value();
					auto block           = specifier_block->getBlock().unlockOpt(ctx);
					if (block.has_value())
						found |= reportStatementsOutsideFunctions(ctx, *block.value());
					break;
				}
				default:
					break;
				}
			}
			return found;
		}

		/**
		 * @brief QueryModuleHOUT helper.
		 * Its implementation assumes it is a helper for the QueryModuleHOUT query and not directly
		 * in other contexts.
		 *
		 * It collects all scopes defined in a given module, that might contain
		 * symbols meaningful for the QueryModuleHOUT query.
		 *
		 * @note It returns ScopesInModuleValue which contains all scopes in the module or
		 * a partial list of scopes that were possible to obtain despite some other failures. The
		 * semantics of this failed state are the same as of a failed QResult (i.e. errors were
		 * already reported), but we still want to return the scopes that we managed to obtain. This
		 * is because if we just failed here, then
		 * almost all of the compilation process would be halted and practically no HELIOS
		 * diagnostics would appear.
		 */
		static GetScopesOutput getScopesInModule(Context& ctx, QKey key) {
			// fetch scopes from main module file
			auto main_file = ctx.query<frontend::QueryMainSourceFile>(key);

			GetScopesOutput output;
			output.scopes.reserve(1'024);  // there will usually be a lot of scopes

			getScopes(ctx, main_file, &output);

			// REPL and script modules run their top-level statements, so they are allowed there.
			if (not ctx.query<frontend::QueryIsReplModule>(key)) {
				auto root = getFilePST(ctx, main_file)->getRootElement().unlock(ctx);
				if (reportStatementsOutsideFunctions(ctx, root->getStatements()))
					output.failed = true;
			}

			// eliminate duplicates with sort:
			std::ranges::sort(output.scopes);
			auto [unique_end, unique_last] = std::ranges::unique(output.scopes);
			output.scopes.erase(unique_end, output.scopes.end());

			// validate output:
			for (auto scope: output.scopes)
				CORE_ASSERT(module(scope) == key, "Module mismatch in QueryModuleHOUT\n");

			return output;
		}

		static auto provide(Context& ctx, QKey key) -> PResult {
			// We want to continue gathering other entities
			// even if some function queries fail,
			// so we store in this variable whether any failure occurred,
			// and return failure at the end if so.
			bool is_failed = false;

			std::vector<ScopeID> scopes_to_process = [&is_failed, &ctx, &key]() {
				auto scopes_in_module = getScopesInModule(ctx, key);
				is_failed |= scopes_in_module.failed;
				return std::move(scopes_in_module.scopes);
			}();

			HOUTUnit out;

			std::vector<query::TaskHandle> scheduled_function_code_tasks;
			std::vector<query::TaskHandle> scheduled_global_data_tasks;

			// Classes are not stored in the HOUTUnit, so we collect their symbols here to be able
			// to check them for duplicates later.
			std::vector<SymID> class_symbols;

			// Imports are resolved lazily, on the first lookup that goes through them. They are
			// collected here and resolved at the end, so that an import nothing uses is reported
			// too.
			std::vector<SymID> import_symbols;

			for (auto scope: scopes_to_process) {
				Ref symbols_in_scope = ctx.query<QuerySymbolsInScope>(scope);
				if (symbols_in_scope->hasFailed()) {
					is_failed = true;
					continue;
				}

				for (auto sym: symbols_in_scope->valueOrPanic()) {
					// Register default constructors for all symbols that need them.
					const auto sym_kind = kind(sym);
					switch (sym_kind) {
					case SymbolKind::Function:
						scheduled_function_code_tasks.emplace_back(
							ctx.schedule<QueryCodeOfFun>(sym)
						);
						break;
					case SymbolKind::Const:
					case SymbolKind::Variable:
						if (sym_kind == SymbolKind::Variable && not isGlobalVar(ctx, sym)) break;
						scheduled_global_data_tasks.emplace_back(
							ctx.schedule<QueryHOUTGlobalData>(sym)
						);
						break;
					case SymbolKind::Class: {
						class_symbols.push_back(sym);
						auto result = appendClassTasks(
							scheduled_function_code_tasks, scheduled_global_data_tasks, sym, ctx
						);
						if (result.isBad()) is_failed = true;
						break;
					}
					case SymbolKind::Import:
						if (isResolvableModuleLevelImport(ctx, sym)) import_symbols.push_back(sym);
						break;
					default:
						break;
					}
				}
			}


			for (auto handler: scheduled_function_code_tasks) {
				// we "catch" failure here to continue gathering other functions:
				auto hout_function = ctx.await<QueryCodeOfFun>(handler);
				if (hout_function->hasFailed()) {
					is_failed = true;
					continue;
				} else {
					auto& func = hout_function->valueOrPanic();
					out.functions.emplace_back(&func);
				}
			}
			for (auto handler: scheduled_global_data_tasks) {
				auto global_data = ctx.await<QueryHOUTGlobalData>(handler);
				if (global_data->hasFailed()) {
					is_failed = true;
					continue;
				} else {
					auto& func = global_data->valueOrPanic();
					out.glob_data.emplace_back(&func);
				}
			}

			if (duplicatesCheck(ctx, out, class_symbols).isBad()) is_failed = true;
			if (duplicatedFieldsCheck(ctx, class_symbols).isBad()) is_failed = true;
			if (collectReplicatedSymbols(ctx, out).isBad()) is_failed = true;
			if (resolveImports(ctx, import_symbols).isBad()) is_failed = true;


			// This is the place where we would check for all the functions and if they return some
			// type, like class or tuple then we can append the destructor.


			if (is_failed) return query::Failed();

			return out;
		}

		/**
		 * @brief Whether @p import_sym has a supported selector and only the top level of a file,
		 * namespaces, specifier blocks and macro expansions enclose it. Other imports are already
		 * reported: an unsupported selector when the symbol is created, an import in a function
		 * body when that body is compiled.
		 */
		static bool isResolvableModuleLevelImport(Context& ctx, SymID import_sym) {
			auto stmt = getSymRef(import_sym)->stmtCast(ctx).value();
			if (not hasSupportedSelector(ctx, stmt)) return false;

			pst::Access<pst::LangElement> element = stmt;
			while (true) {
				auto pst_parent = getPSTElementParent(ctx, element);
				if (not pst_parent.isLangElement()) return true;
				element = pst_parent.getAsLangElement().unlock(ctx);
				switch (element->getElementKind()) {
				case pst::ElementKind::TopLevel:
				case pst::ElementKind::Namespace:
				case pst::ElementKind::SpecifierBlock:
				case pst::ElementKind::CodeBlock:
				case pst::ElementKind::Expand:
					break;
				default:
					return false;
				}
			}
		}

		/**
		 * @brief Resolves every import in @p import_symbols, so that an import pointing at
		 * nothing is reported even when no name is looked up through it.
		 *
		 * Failures are not rethrown: all imports are resolved and BAD is returned if any failed.
		 */
		static base::OkBad resolveImports(Context& ctx, const std::vector<SymID>& import_symbols) {
			base::OkBad result = base::OK;
			for (auto import_sym: import_symbols) {
				auto target = ctx.query<QueryResolveUsingImport>({
					.symbol            = import_sym,
					.keep_whole_chains = false,
				});
				if (target->hasFailed()) result = base::BAD;
			}
			return result;
		}

		/**
		 * @brief Reports a duplicated definition diagnostic if a `SymID`s mangled name collides
		 * with a previously seen definition.
		 *
		 * @param seen_declarations Mangled names seen so far, mapped to the source position of the
		 * first definition that used them.
		 * @param sym_id The new SymID being inserted.
		 * @param stable_pos Source position of the definition.
		 * @return `true` if `sym_id` duplicates an earlier definition.
		 */
		static bool reportIfDuplicate(
			query::Context&                                  ctx,
			base::HashMap<base::StrID, dia::StablePosition>& seen_declarations,
			SymID                                            sym_id,
			base::StrID                                      original_name,
			dia::StablePosition                              stable_pos
		) {
			base::StrID mangled_name = compiler::helios::mangler::getSimpleMangledName(ctx, sym_id);
			if (mangled_name.isBad()) return false;

			// Allow duplicate mangled names for symbols with backend-dependent implementations.
			if (hasAttribute<attributes::DVMOnlyImpl>(sym_id)
			    or hasAttribute<attributes::NativeOnlyImpl>(sym_id)) {
				return false;
			}

			return reportIfNameTaken(
				ctx, seen_declarations, mangled_name, original_name, stable_pos
			);
		}

		/**
		 * @brief Reports a duplicated definition diagnostic if @p key_name was already registered
		 * in @p seen_declarations, and registers it otherwise.
		 *
		 * @param seen_declarations Names seen so far, mapped to the source position of the first
		 * definition that used them.
		 * @param key_name Name the definition is registered under (mangled for module level
		 * symbols, the plain name for class fields).
		 * @param original_name Name of the definition as written in the source code.
		 * @param stable_pos Source position of the definition.
		 * @return `true` if an earlier definition already used @p key_name.
		 */
		static bool reportIfNameTaken(
			query::Context&                                  ctx,
			base::HashMap<base::StrID, dia::StablePosition>& seen_declarations,
			base::StrID                                      key_name,
			base::StrID                                      original_name,
			dia::StablePosition                              stable_pos
		) {
			auto entry = seen_declarations.find(key_name);
			if (entry == seen_declarations.end()) {
				seen_declarations.put(key_name, stable_pos);
				return false;
			}

			auto error = makeBox<dia::DuplicatedDefinitionError>(original_name.str(), stable_pos);

			// Point the user at the previous declaration.
			error->addAttachedMessage(
				makeBox<dia::PlaceholderNote>("Previous declaration here.", entry->value)
			);

			ctx.log(std::move(error));

			return true;
		}

		/**
		 * @brief Reports fields declared more than once inside the same class.
		 *
		 * @param class_symbols Class symbols of the unit.
		 * @return `base::BAD` if at least one class declares the same field name twice. The caller
		 * is responsible for failing the query gracefully; this must not throw, as
		 * `QueryModuleHOUT` does not catch query-failure exceptions thrown from `provide`.
		 */
		static base::OkBad duplicatedFieldsCheck(
			query::Context& ctx, const std::vector<SymID>& class_symbols
		) {
			bool found_duplicate = false;

			for (SymID class_sym: class_symbols) {
				Ref class_data = ctx.query<QueryClassSymbolData>(class_sym);
				// A class we could not resolve is already diagnosed elsewhere.
				if (class_data->hasFailed()) continue;

				base::HashMap<base::StrID, dia::StablePosition> seen_fields;

				for (const auto& field:
				     class_data->valueOrPanic().declared_interface.getAnyFieldsView()) {
					const SymID field_sym = field.getSymbol();
					if_opt_some(maybeSymbolPst(field_sym), pst) {
						if (reportIfNameTaken(
								ctx,
								seen_fields,
								name(field_sym),
								name(field_sym),
								pst.unlock(ctx)->getStablePosition()
							))
							found_duplicate = true;
					}
				}
			}
			return found_duplicate ? base::BAD : base::OK;
		}

		/**
		 * @brief Reports duplicated definitions of functions, globals and classes sharing a
		 * mangled name.
		 *
		 * @param class_symbols Class symbols of the unit.
		 * @return `base::BAD` if at least one duplicate was found. The caller is responsible for
		 * failing the query gracefully; this must not throw, as `QueryModuleHOUT` does not catch
		 * query-failure exceptions thrown from `provide`.
		 */
		static base::OkBad duplicatesCheck(
			query::Context& ctx, const HOUTUnit& unit, const std::vector<SymID>& class_symbols
		) {
			base::HashMap<base::StrID, dia::StablePosition> seen_declarations;
			bool                                            found_duplicate = false;

			for (const auto& func: unit.functions) {
				if_opt_some(func->origin.getStablePosition(), stable_pos) {
					if (reportIfDuplicate(
							ctx,
							seen_declarations,
							func->declaration->original_symbol,
							func->declaration->original_name,
							stable_pos
						))
						found_duplicate = true;
				}
			}

			for (const auto& global: unit.glob_data) {
				if_opt_some(global->origin.getStablePosition(), stable_pos) {
					if (reportIfDuplicate(
							ctx,
							seen_declarations,
							global->helios_symbol,
							global->original_name,
							stable_pos
						))
						found_duplicate = true;
				}
			}

			for (SymID class_sym: class_symbols) {
				if_opt_some(maybeSymbolPst(class_sym), pst) {
					auto stable_pos = pst.unlock(ctx)->getStablePosition();
					if (reportIfDuplicate(
							ctx, seen_declarations, class_sym, name(class_sym), stable_pos
						))
						found_duplicate = true;
				}
			}
			return found_duplicate ? base::BAD : base::OK;
		}

		/**
		 * Append the methods and static variables of a class.
		 */
		static base::OkBad appendClassTasks(
			std::vector<query::TaskHandle>& out_function_code_tasks,
			std::vector<query::TaskHandle>& out_global_data_tasks,
			const SymID                     class_sym,
			Context&                        ctx
		) {
			CORE_ASSERT(
				kind(class_sym) == SymbolKind::Class,
				"Invalid argument exception: expected class symbol"
			);

			const auto class_type = ctx.query<tsh::QueryClassType>(class_sym);
			// The interface of a class we could not resolve is already diagnosed by the query
			// that builds it, and `provide` must not let its failure escape as an exception.
			Ref interface_result = class_type.getInterfaceResult(ctx);
			if (interface_result->hasFailed()) return base::BAD;
			Ref interface = &interface_result->valueOrPanic();


			for (const auto& method: interface->getAnyMethodsView()) {
				auto method_sym = method.getSymbol();
				// We only here add the methods that are owner only.
				if (emissionPolicy(method_sym) != EmissionPolicy::OwnerOnly) continue;

				// @TODO: #1956 remove this if when ZST refs are supported
				// we fail here, because otherwise we try to lower a self pointer to a ZST type and
				// llvm panics. This check is put inside the for, to only check it if the methods
				// are actually present, and to provide a more specific error location.
				if (not class_type.carriesInformation(ctx)) {
					ctx.log<dia::NotYetImplementedCodeError>(
						"Methods of zero-sized classes are not yet implemented due to ZST not "
						"being properly supported yet.",
						maybeSymbolPst(method.getSymbol()).map([&](auto pst) {
							return pst.unlock(ctx)->getStablePosition();
						})
					);
					return base::BAD;
				}

				out_function_code_tasks.push_back(ctx.schedule<QueryCodeOfFun>(method_sym));
			}

			for (const auto& field: interface->getStaticFieldsView()) {
				auto sym = field.getSymbol();
				out_global_data_tasks.push_back(ctx.schedule<QueryHOUTGlobalData>(sym));
			}
			return base::OK;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryModuleHOUT);

	struct IMPLEMENT_QUERY(QueryModuleHOUTRecursively, query::QResult<std::vector<CRef<HOUTUnit>>>) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			auto current_unit = &ctx.query<QueryModuleHOUT>(key)->valueOrThrow();

			auto submodules = ctx.query<frontend::QuerySubmodules>(key);

			if (submodules->empty()) return std::vector<CRef<HOUTUnit>>{ current_unit };

			std::vector<std::vector<CRef<HOUTUnit>>> sub_results;
			sub_results.reserve(submodules->size());

			size_t total_elements = 1;

			for (auto submodule: *submodules) {
				auto sub_hout
				    = ctx.query<QueryModuleHOUTRecursively>(submodule.value).valueOrThrow();
				total_elements += sub_hout.size();

				sub_results.emplace_back(std::move(sub_hout));
			}

			std::vector<CRef<HOUTUnit>> out;
			out.reserve(total_elements);

			out.emplace_back(current_unit);

			for (auto& sub_vec: sub_results) out.insert(out.end(), sub_vec.begin(), sub_vec.end());

			return out;
		}

		QUERY_AUTO_CACHE_COPY
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryModuleHOUTRecursively);

	struct IMPLEMENT_QUERY(QueryTopLevelEntities, query::QResult<HOUTUnit>) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			// go over all top level symbols and get theirs hout
			// store it in some vector or something
			// lookup all and stuff

			auto main_file_root_scope = queryRootScopeOfMainModuleFile(ctx, key);

			Ref symbols_in_module_root
			    = &ctx.query<QuerySymbolsInScope>(main_file_root_scope)->valueOrThrow();

			HOUTUnit out;

			for (auto sym: *symbols_in_module_root) {
				// grab constants:
				if (kind(sym) == SymbolKind::Const)
					out.glob_data.emplace_back(&ctx.query<QueryHOUTGlobalData>(sym)->valueOrThrow());
				if (kind(sym) == SymbolKind::Variable and isGlobalVar(ctx, sym))
					out.glob_data.emplace_back(&ctx.query<QueryHOUTGlobalData>(sym)->valueOrThrow());
				// grab functions:
				if (kind(sym) == SymbolKind::Function)
					out.functions.emplace_back(&ctx.query<QueryCodeOfFun>(sym)->valueOrThrow());
			}

			return out;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTopLevelEntities);
}
