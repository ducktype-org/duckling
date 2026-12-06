// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file lookup_result.hpp
 */

#pragma once

#include <helios/hout/origin.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <base/pointers/box.hpp>

#include <query_framework/context/context_fd.hpp>
#include <query_framework/query_result.hpp>

#include <vector>

namespace compiler::helios::code {
	struct Expr;
}

namespace compiler::helios {
	/**
	 * @brief One symbol found by a lookup, together with the symbols it is accessed through and the
	 * `using`/`import` symbols it was found through.
	 */
	struct LookupPath final {
		/**
		 * @brief The symbols that are actually needed for the expression from the path.
		 * For example:
		 * `ns1.ns2.value` -> [value]
		 * `Cls.f1 (static field).f2 (non-static field) -> [f1, f2]
		 * `module1.var1.foo (non-static method) -> [var1, foo]
		 */
		std::vector<SymID> symbols;

		/**
		 * @brief The `using`/`import` symbols the found symbol was found through, the outermost
		 * first. They do not take part in the access, they are only for diagnostics and tooling.
		 * For example:
		 * @code
		 * var a: Cls;
		 * namespace N { using a.*; }  # u2
		 * using N.*;                  # u1
		 * @endcode
		 * -> `via = [u1, u2]`
		 */
		std::vector<SymID> via{};

		/**
		 * @brief The found symbol.
		 */
		[[nodiscard]]
		SymID leaf() const;

		/**
		 * @brief Whether the path stands for an access expression on a value, i.e. there are
		 * symbols above the leaf, like the `v` of `v.x`.
		 */
		[[nodiscard]]
		bool constructsAccessExpr() const;

		/**
		 * @brief The expression evaluating to the found symbol.
		 * For example when path is like `[var1, f1 (non-static field)]` it constructs
		 * `AccessExpr(f1, var1)`.
		 *
		 * @note Fails, with a logged error, for a path that does not contain such a symbol or has
		 * something else than fields below it.
		 */
		query::QResult<Box<code::Expr>> asExpression(
			query::Context& ctx, code::ElementOrigin origin
		) const;
	};

	/**
	 * @brief The symbols found by a lookup, every path being one found symbol.
	 */
	struct LookupResult final {
		std::vector<LookupPath> paths;

		/**
		 * @brief Paths to the symbols of the looked-up name that are hidden by their visibility
		 * from the scope the lookup was performed in. They are never a result of the lookup.
		 */
		std::vector<LookupPath> inaccessible;

		/**
		 * Check if lookup hasn't found anything.
		 * @return True if empty, false otherwise.
		 */
		[[nodiscard]]
		bool isEmpty() const;

		/**
		 * Check if lookup has found exactly one symbol.
		 * @return True if exactly one, false otherwise.
		 */
		[[nodiscard]]
		bool isSingle() const;

		/**
		 * Check if the lookup has found any symbol that it had to hide because of its visibility.
		 * @return True if it has found one, false otherwise.
		 */
		[[nodiscard]]
		bool hasInaccessible() const;

		/**
		 * @brief The found symbols, which are the leaves of all the paths.
		 */
		[[nodiscard]]
		std::vector<SymID> leaves() const;

		/**
		 * @brief The only found symbol.
		 * @warning Panics if the result is not single.
		 */
		[[nodiscard]]
		SymID uniqueLeaf() const;

		/**
		 * @brief Whether some path stands for an access expression (@see
		 * LookupPath::constructsAccessExpr).
		 */
		[[nodiscard]]
		bool constructsAccessExpr() const;

		/**
		 * @brief The expressions of all the paths (@see LookupPath::asExpression).
		 */
		query::QResult<std::vector<Box<code::Expr>>> asExpressions(
			query::Context& ctx, code::ElementOrigin origin
		) const;
	};

	/**
	 * @brief The path to the leaf of @p inner, which was found in what @p outer leads to.
	 *
	 * The symbols of @p outer are kept only when the first symbol of @p inner is a non-static
	 * field or method, which needs them as its object, like the `v` of `v.x`. Otherwise they only
	 * qualify @p inner and are dropped, like the `v` of `v.static_field`. The `via` of @p outer
	 * comes before the `via` of @p inner.
	 *
	 * Given paths holding only their access, the result holds only its access too: its first
	 * symbol is the root of the access and all the others are non-static fields or methods.
	 */
	LookupPath joinPaths(query::Context& ctx, LookupPath outer, const LookupPath& inner);
}
