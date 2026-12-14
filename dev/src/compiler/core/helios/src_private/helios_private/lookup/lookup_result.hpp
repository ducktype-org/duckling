// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file lookup_result.hpp
 */

#pragma once

#include <frontend/pst_parser/access/access_pst.hpp>
#include <helios/hout/origin.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <base/collections/optional.hpp>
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
		// @TODO: #4319 Use a short vector for `symbols` and `via`.
		/**
		 * @brief The symbols that are actually needed for the expression from the path.
		 * For example:
		 * `ns1.ns2.value` -> [value]
		 * `Cls.f1 (static field).f2 (non-static field)` -> [f1, f2]
		 * `module1.var1.foo (non-static method)` -> [var1, foo]
		 *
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
		 * @brief The path of @p symbol found directly, with no symbols above it and no
		 * `using`/`import` it was found through.
		 */
		[[nodiscard]]
		static LookupPath ofSymbol(SymID symbol);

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
		 * @brief The expression evaluating to the found symbol, accessed through all the symbols
		 * of the path.
		 *
		 * When the first symbol is an instance member, the path is accessed on @p object, otherwise
		 * the first symbol is named on its own (@see exprOfSymbol). For example
		 * `[var1, f1 (non-static field)]` constructs `AccessExpr(var1, f1)` and `[p, x]` on the
		 * object `c` constructs `AccessExpr(AccessExpr(c, p), x)`.
		 *
		 * @note Fails, with a logged error at @p element, for a symbol that cannot be named and for
		 * a method accessed without a call.
		 * @warning @p object has to be given exactly when the first symbol is an instance member.
		 */
		query::QResult<Box<code::Expr>> asExpression(
			query::Context&                 ctx,
			code::ElementOrigin             origin,
			pst::Access<pst::LangElement>   element,
			base::Optional<Box<code::Expr>> object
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
		 * Check if lookup hasn't found anything (inaccessible are ignored)
		 * @return True if empty, false otherwise.
		 */
		[[nodiscard]]
		bool isEmpty() const;

		/**
		 * Check if lookup has found exactly one symbol (inaccessible are ignored).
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
	};

	/**
	 * @brief The expression naming @p symbol, which is not an instance member.
	 *
	 * A class becomes the type literal of its type, a constant holding a type becomes that type,
	 * so `const C = Cls;` behaves exactly like `Cls`, and any other symbol becomes an identifier.
	 * Fails, with a logged error at @p element, for a symbol that cannot be named on its own,
	 * like a method.
	 */
	query::QResult<Box<code::Expr>> exprOfSymbol(
		query::Context&               ctx,
		SymID                         symbol,
		code::ElementOrigin           origin,
		pst::Access<pst::LangElement> element
	);

	/**
	 * @brief The path to the leaf of @p inner, which was found in what @p outer leads to.
	 *
	 * Keeps the minimal information required to construct an expression in the merged path,
	 * so it is stripped down. It is only used in the LookupFromScope.
	 */
	LookupPath joinPaths(query::Context& ctx, LookupPath outer, const LookupPath& inner);
}
