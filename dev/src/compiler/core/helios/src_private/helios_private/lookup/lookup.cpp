// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "lookup.hpp"

#include <frontend/module_tree/queries.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/selector.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/extend_cpp/variant_match.hpp>
#include <base/extend_cpp/vector_utils.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <algorithm>
#include <iterator>
#include <ranges>
#include <unordered_set>

namespace compiler::helios {
	ScopeID scopeOfNamespaceLike(query::Context& ctx, SymID symbol) {
		if (kind(symbol) == SymbolKind::Module) {
			auto module_id = getSymRef(symbol)->getGeneratedData<defgen::Module>()->module_id;
			return queryRootScopeOfMainModuleFile(ctx, module_id);
		}
		CORE_ASSERT(kind(symbol) == SymbolKind::Namespace, "Invalid call");
		return queryBodyCodeScopeFor(ctx, getSymRef(symbol)->stmtCast(ctx).value());
	}

	namespace {
		pst::Access<pst::Selector> selectorOf(query::Context& ctx, SymID symbol) {
			return usingImportSelector(ctx, getSymRef(symbol)->stmtCast(ctx).value());
		}

		/**
		 * @brief The dotted prefix (`a.b` of `a.b.*` / `a.b as c`) of a single selector.
		 */
		std::vector<pst::AccessLocked<pst::IdentifierWrapper>> selectorPath(
			pst::Access<pst::Selector> selector
		) {
			std::vector<pst::AccessLocked<pst::IdentifierWrapper>> path;
			path.reserve(selector->numberOfNames());
			for (usize i = 0; i < selector->numberOfNames(); i++)
				path.push_back(selector->getNameByIndex(i));
			return path;
		}

		SymID symOfModule(query::Context& ctx, frontend::ModuleID id) {
			return ctx.query<defgen::QueryGeneratedSymbol>({
				.name                  = frontend::moduleName(id),
				.generated_symbol_data = defgen::Module{ .module_id = id },
			});
		}
	}

	bool usingImportProvidesName(
		query::Context& ctx, SymID symbol, base::StrID name, bool with_wildcards
	) {
		CORE_ASSERT(
			kind(symbol) == SymbolKind::Using or kind(symbol) == SymbolKind::Import, "Invalid call"
		);
		auto selector = selectorOf(ctx, symbol);
		switch (selector->getTailKind()) {
		case pst::SelectorTail::As:
			return selector->getAsName().value().unlockIfLocked(ctx)->unwrap() == name;
		case pst::SelectorTail::None: {
			if (selector->numberOfNames() == 0) return false;
			auto last_name = selector->getNameByIndex(selector->numberOfNames() - 1);
			return last_name.unlockIfLocked(ctx)->unwrap() == name;
		}
		case pst::SelectorTail::Star:
			return with_wildcards;
		case pst::SelectorTail::Nested:
			return false;
		}
		CORE_PANIC("Unhandled selector tail kind");
	}

	struct IMPLEMENT_QUERY(QueryResolveUsingImport, query::QResult<UsingImportTarget>) {
		using SelectorPath = std::vector<pst::AccessLocked<pst::IdentifierWrapper>>;

		/**
		 * @brief The selector of the `using`/`import` @p symbol, if it is of a form that is
		 * compiled: the only selector of the statement, with neither `hides` nor a nested selector
		 * list. Other forms are logged as not supported yet and fail.
		 */
		static query::QResult<pst::Access<pst::Selector>> supportedSelector(
			Context& ctx, SymID symbol
		) {
			auto stmt     = getSymRef(symbol)->stmtCast(ctx).value();
			auto selector = usingImportSelector(ctx, stmt);
			auto keyword  = kind(symbol) == SymbolKind::Using ? "using" : "import";

			auto not_supported = [&](std::string_view what) -> query::Failed {
				ctx.log<dia::NotYetImplementedCodeError>(
					base::strConcat(what, " is not supported yet."), selector->getStablePosition()
				);
				return {};
			};

			if (usingImportSelectors(stmt).unlock(ctx)->size() > 1)
				return not_supported(base::strConcat("More than one selector in `", keyword, "`"));
			if (selector->getTailKind() == pst::SelectorTail::Nested)
				return not_supported(base::strConcat("A nested selector list in `", keyword, "`"));
			if (selector->numberOfHides() > 0)
				return not_supported(base::strConcat("`hides` in `", keyword, "`"));
			return selector;
		}

		/**
		 * @brief The chain of @p names, looked up one after another starting from @p start.
		 *
		 * Every name has to be found uniquely. When @p start is a symbol, it is the root of the
		 * chain. The `using`/`import` symbols the names are found through make up its `via`.
		 * Unless @p keep_whole_chains, the chain holds only the access to its leaf (@see
		 * joinPaths).
		 *
		 * The names are looked up without wildcards: a wildcard cannot be part of what another
		 * wildcard points at, and following them here would make resolving a `using N.*;` ask the
		 * very scope it lives in for `N` again.
		 */
		static query::QResult<LookupPath> resolveChain(
			Context&                     ctx,
			std::variant<ScopeID, SymID> start,
			const SelectorPath&          names,
			bool                         keep_whole_chains
		) {
			LookupPath chain;
			if (v_matches(start, SymID)) chain.symbols.push_back(v_get(start, SymID));

			for (const auto& name_locked: names) {
				auto interface = VARIANT_VISIT(
					start,
					VISIT_CASE_VAL(ScopeID, id, HInterface::ofScopeWithParents(id)),
					VISIT_CASE_VAL(SymID, id, HInterface::ofSymbol(ctx, id))
				);
				auto name = name_locked.unlock(ctx);
				UNPACK_QRESULT_MOVE(
					CRef<LookupPath> step =,
					interface.lookupExpectSingle(
						name->getStablePosition(), ctx, name->unwrap(), { .with_wildcards = false }
					)
				);
				if (keep_whole_chains) {
					base::appendToVector(chain.symbols, step->symbols);
					base::appendToVector(chain.via, step->via);
				} else {
					chain = joinPaths(ctx, std::move(chain), *step);
				}
				start = step->leaf();
			}
			return chain;
		}

		/**
		 * @brief The chain of a `using` selector, looked up from the scope the `using` is in.
		 */
		static query::QResult<LookupPath> resolveUsingPath(
			Context& ctx, SymID symbol, pst::Access<pst::Selector> selector, bool keep_whole_chains
		) {
			return resolveChain(ctx, scope(symbol), selectorPath(selector), keep_whole_chains);
		}

		/**
		 * @brief The chain of an `import` selector.
		 *
		 * The prefix of the selector is a module path, so the lookup continues in the root scope
		 * of that module.
		 */
		static query::QResult<LookupPath> resolveImportPath(
			Context& ctx, SymID symbol, pst::Access<pst::Selector> selector, bool keep_whole_chains
		) {
			auto path_idents = selectorPath(selector);

			// Phase 1: follow the path through the module tree while it names modules.
			usize names_taken    = 0;
			auto  current_module = module(scope(symbol));
			for (; names_taken < path_idents.size(); names_taken++) {
				auto lookup_name = path_idents.at(names_taken).unlock(ctx)->unwrap();
				auto maybe_imported_module
				    = frontend::getRelativeModule(ctx, current_module, { lookup_name });
				if (not maybe_imported_module) {
					// The first name has to be a module, the rest may already be its contents.
					if (names_taken == 0) {
						ctx.log<dia::PlaceholderError>(
							"Module not found.", selector->getStablePosition()
						);
						return query::Failed();
					}
					break;
				}
				current_module = maybe_imported_module.value();
			}

			// Phase 2: what is left of the path names items inside the module found above.
			// Nothing left means the selector points at the module itself.
			return resolveChain(
				ctx,
				symOfModule(ctx, current_module),
				SelectorPath(
					path_idents.begin() + base::safeIntConv<int>(names_taken), path_idents.end()
				),
				keep_whole_chains
			);
		}

		static auto provide(Context& ctx, const QKey& key) -> PResult {
			const auto symbol_kind = kind(key.symbol);
			CORE_ASSERT(
				symbol_kind == SymbolKind::Using or symbol_kind == SymbolKind::Import, "Invalid call"
			);

			UNPACK_QRESULT(auto selector =, supportedSelector(ctx, key.symbol));
			UNPACK_QRESULT_MOVE(
				LookupPath chain =,
				symbol_kind == SymbolKind::Using
					? resolveUsingPath(ctx, key.symbol, selector, key.keep_whole_chains)
					: resolveImportPath(ctx, key.symbol, selector, key.keep_whole_chains)
			);
			auto pointed = chain.leaf();

			if (selector->getTailKind() != pst::SelectorTail::Star)
				return UsingImportTarget{ TargetExpr{ std::move(chain) } };

			switch (kind(pointed)) {
			case SymbolKind::Module:
			case SymbolKind::Namespace:
				return UsingImportTarget{ TargetScope{
					.scope = scopeOfNamespaceLike(ctx, pointed),
					.chain = key.keep_whole_chains ? std::move(chain) : LookupPath{},
				} };
			case SymbolKind::Class:
			case SymbolKind::Variable:
			case SymbolKind::Parameter:
			case SymbolKind::Const:
			case SymbolKind::Field:
				return UsingImportTarget{ WildcardExpr{ std::move(chain) } };
			default:
				ctx.log<dia::NotYetImplementedCodeError>(
					"Wildcard of a symbol that has no interface.", selector->getStablePosition()
				);
				return query::Failed();
			}
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryResolveUsingImport);

	base::Bit256 KeyOf_ResolveUsingImport::queryUnstablePerfectHash() const {
		return { symbol.queryUnstablePerfectHash(), static_cast<u64>(keep_whole_chains), 0, 0 };
	}

	base::Bit256 KeyOf_LookupFromScope::queryUnstablePerfectHash() const {
		return { scope.queryUnstablePerfectHash(),
		         std::hash<base::StrID>()(name),
		         static_cast<u64>(with_wildcards),
		         static_cast<u64>(with_parents) | (static_cast<u64>(stop_when_found) << 1) };
	}

	struct IMPLEMENT_QUERY(QueryLookupFromScope, query::QResult<LookupResult>) {
		/**
		 * @brief Whether @p path holds only the symbols of its access: all its symbols but the
		 * first are non-static fields or methods (@see joinPaths).
		 */
		static bool isNormalizedPathForm(Context& ctx, const LookupPath& path) {
			return std::ranges::all_of(path.symbols | std::views::drop(1), [&ctx](SymID symbol) {
				return isInstanceMember(ctx, symbol);
			});
		}

		struct SymbolsHash final {
			std::size_t operator()(const std::vector<SymID>& symbols) const {
				std::size_t hash = 0;
				for (const SymID symbol: symbols)
					hash ^= std::hash<SymID>()(symbol) + 0x9e'37'79'b9'7f'4a'7c'15 + (hash << 6)
					      + (hash >> 2);
				return hash;
			}
		};

		/**
		 * @brief The `symbols` of the paths already found by the lookup, accessible or not.
		 *
		 * Paths with the same `symbols` give the same access, so only the first found one is kept.
		 * The `via` is not compared: reaching a symbol through another `using`/`import` does not
		 * make it another result.
		 */
		using SeenAccesses = std::unordered_set<std::vector<SymID>, SymbolsHash>;

		/**
		 * @brief @p inner, found through the `using`/`import` @p using_import, whose resolved
		 * chain is @p chain (@see joinPaths).
		 */
		static LookupPath throughUsingImport(
			Context& ctx, SymID using_import, const LookupPath& chain, const LookupPath& inner
		) {
			LookupPath path = joinPaths(ctx, chain, inner);
			path.via.insert(path.via.begin(), using_import);
			return path;
		}

		/**
		 * @brief Searches @p start and all the scopes its `using`/`import` symbols lead to,
		 * skipping the scopes in @p visited and the paths whose `symbols` are in @p seen. Returns
		 * the paths found there, the `using`/`import` symbols they were found through being their
		 * `via`. The `symbols` of all the returned paths, the inaccessible ones too, are added to
		 * @p seen.
		 */
		static query::QResult<LookupResult> searchScope(
			Context&                     ctx,
			const KeyOf_LookupFromScope& key,
			ScopeID                      start,
			std::unordered_set<ScopeID>& visited,
			SeenAccesses&                seen
		) {
			LookupResult found;
			if (not visited.insert(start).second) return found;

			const auto add_unseen = [&ctx, &seen](std::vector<LookupPath>& into, LookupPath path) {
				CORE_ASSERT(isNormalizedPathForm(ctx, path), "Lookup path has invalid form.");
				if (seen.insert(path.symbols).second) into.push_back(std::move(path));
			};

			UNPACK_QRESULT_CREF(
				CRef<std::vector<SymID>> symbols = &,
				ctx.query<QueryLookupInScope>({ start, key.name, key.with_wildcards })
			);

			for (const SymID sym: *symbols) {
				if (kind(sym) != SymbolKind::Using and kind(sym) != SymbolKind::Import) {
					add_unseen(found.paths, LookupPath{ .symbols = { sym } });
					continue;
				}

				UNPACK_QRESULT_CREF(
					const UsingImportTarget& target =,
					ctx.query<QueryResolveUsingImport>({ .symbol = sym, .keep_whole_chains = false })
				);
				variant_match(target) {
					variant_case(TargetScope, target_scope) {
						UNPACK_QRESULT_MOVE(
							LookupResult in_scope =,
							searchScope(ctx, key, target_scope.scope, visited, seen)
						);
						for (LookupPath& in_scope_path: in_scope.paths) {
							in_scope_path.via.insert(in_scope_path.via.begin(), sym);
							found.paths.push_back(std::move(in_scope_path));
						}
						for (LookupPath& hidden: in_scope.inaccessible) {
							hidden.via.insert(hidden.via.begin(), sym);
							found.inaccessible.push_back(std::move(hidden));
						}
					}
					variant_case(TargetExpr, target_expr) {
						add_unseen(
							found.paths,
							throughUsingImport(ctx, sym, LookupPath{}, target_expr.chain)
						);
					}
					variant_case(WildcardExpr, wildcard) {
						UNPACK_QRESULT_CREF(
							CRef<LookupResult> inner = &,
							HInterface::ofSymbol(ctx, wildcard.chain.leaf())
								.lookup(ctx, key.name, { .with_wildcards = key.with_wildcards })
						);
						for (const LookupPath& inner_path: inner->paths) {
							add_unseen(
								found.paths, throughUsingImport(ctx, sym, wildcard.chain, inner_path)
							);
						}
						for (const LookupPath& hidden: inner->inaccessible) {
							add_unseen(
								found.inaccessible,
								throughUsingImport(ctx, sym, wildcard.chain, hidden)
							);
						}
					}
				}
			}

			return found;
		}

		static auto provide(Context& ctx, const QKey& key) -> PResult {
			std::unordered_set<ScopeID> visited;
			SeenAccesses                seen;
			LookupResult                result;

			const auto search = [&](ScopeID scope) -> query::QResult<std::monostate> {
				UNPACK_QRESULT_MOVE(auto found =, searchScope(ctx, key, scope, visited, seen));
				std::ranges::move(found.paths, std::back_inserter(result.paths));
				base::appendToVector(result.inaccessible, found.inaccessible);
				return std::monostate{};
			};

			base::Optional<ScopeID> current = key.scope;

			while (current.has_value()) {
				if (search(current.value()).hasFailed()) return query::Failed();

				if (not key.with_parents) break;
				if (key.stop_when_found and not result.paths.empty()) return result;

				current = enclosingScope(ctx, current.value());
			}

			// Bring the default prelude modules into scope, as if every module wrote
			// `import <module>.*;`. A no-op under --no-std.
			if (key.with_parents) {
				for (const ScopeID prelude_scope: *ctx.query<QueryImplicitPreludeScopes>({}))
					if (search(prelude_scope).hasFailed()) return query::Failed();
			}

			return result;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryLookupFromScope);
}
