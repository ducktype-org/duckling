// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "lookup_result.hpp"

#include <helios/scope_id.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <base/collections/optional.hpp>
#include <base/types/bit256.hpp>

#include <query_framework/context/context_fd.hpp>
#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>
#include <string_id/string_id.hpp>

#include <variant>
#include <vector>

namespace compiler::helios {
	struct TargetScope final {
		/// The scope the using points to.
		ScopeID scope;
		/// The lookup path that we went through to get to the scope.
		LookupPath chain;
	};

	struct TargetExpr final {
		/// The path that should build the expression.
		LookupPath chain;
	};

	struct WildcardExpr final {
		/// The path that should build the expression.
		LookupPath chain;
	};

	/**
	 * @brief A compiled `using`/`import`.
	 * They differ based on the symbol they point to (ex. a module or a variable)
	 * and if they have a wildcard at the end (ex. `using a.*` vs `using a.b`).
	 * * `TargetScope` -- the module or namespace followed by a wildcard selector, ex. `using
	 * ns1.ns2.*`.
	 * * `TargetExpr` -- the path that points to some symbol or expression that is not followed by a
	 * wildcard, ex. `using var1.var2;` or `using ns1.ns2`
	 * * `WildcardExpr` -- when we use a wildcard on a expression-value, for example `using var1.*;`
	 */
	using UsingImportTarget = std::variant<TargetScope, TargetExpr, WildcardExpr>;

	struct KeyOf_ResolveUsingImport final {
		SymID symbol;

		/**
		 * @brief Keep the whole chains named by the selector. When false, the chains keep only
		 * the symbols taking part in the access to their leaf. For example the chain of
		 * a `TargetScope` is empty. True useful for Language Server.
		 * Example: `using ns1.ns2.*`.
		 * With this false this evaluates to `TargetScope{scope = ns2, chain = {}}`, with this true
		 * it evaluates to `TargetScope{scope = ns2, chain = {ns1, ns2}}`.
		 */
		bool keep_whole_chains{};

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const;
	};

	/**
	 * @brief Resolves what the selector of a `using`/`import` symbol points at.
	 * It is independent of the looked-up name, nothing is looked up inside the target. Every name
	 * of the selector has to be found uniquely.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryResolveUsingImport,
		KeyOf_ResolveUsingImport,
		CRef<query::QResult<UsingImportTarget>>,
		({})
	);

	/**
	 * @brief Can the `using`/`import` @p symbol provide @p name, judging by its selector alone.
	 * Wildcard selectors provide every name when @p with_wildcards is set.
	 */
	query::QResult<bool> usingImportProvidesName(
		query::Context& ctx, SymID symbol, base::StrID name, bool with_wildcards
	);

	/**
	 * @brief Scope holding the contents of the module or namespace @p symbol.
	 */
	ScopeID scopeOfNamespaceLike(query::Context& ctx, SymID symbol);

	struct KeyOf_LookupFromScope final {
		ScopeID     scope;
		base::StrID name;

		/**
		 * @brief Include the wildcard usings and imports (`using a.*`). Disabled for the lookup
		 * of the using target - the `a` in the example above - otherwise it would cycle.
		 */
		bool with_wildcards;

		/**
		 * @brief Continue the lookup in the enclosing scopes, the REPL history and the prelude.
		 */
		bool with_parents;

		/**
		 * @brief Stop at the first searched scope, together with what its `using`/`import`
		 * symbols lead to, where the name is found.
		 *
		 * The lookup priorities are to be revisited in #3790.
		 */
		bool stop_when_found = true;

		/**
		 * @brief A `using`/`import` symbol the lookup does not see. Set while resolving the
		 * selector of that symbol: a selector never points through its own `using`/`import`.
		 */
		base::Optional<SymID> excluded_using_import{};

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const;
	};

	/**
	 * @brief Performs lookup of single name starting from given scope.
	 *
	 * Follows the using/imports based on the query key and builds the LookupResult.
	 * Goes through the parents of the scopes.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryLookupFromScope, KeyOf_LookupFromScope, CRef<query::QResult<LookupResult>>, ({})
	);
}
