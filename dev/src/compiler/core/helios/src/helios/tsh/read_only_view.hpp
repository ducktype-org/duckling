// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file read_only_view.hpp
 * @brief What can be done with a place reached through a read-only view (`ref T`, `ptr T`, etc.).
 *
 * References and slices are deeply immutable and pointers are shallow, which means through a
 * read-only view nothing reachable through references or slices may be written to, while a pointer
 * keeps its own access.
 *
 * In order to achieve that, we need three things:
 * - (1) A place reached through a read-only view (BehindReadOnlyView) may not be written to.
 * - (2) The references and slices held by value in such a place are read-only too (since they are
 *       deep), also inside tuples, variants, optionals and static arrays (@see `withReadOnlyRefs`).
 *       Pointers do not become read-only, since they are shallow.
 * - (3) One problem with the above is that we can't just change classes field types like we can
 *       with other types. Thus a copy of a class holding a `ref mut` or a `slice mut` out of an
 *       immutable place is refused (@see `copiesWriteAccessFromRef`).
 *
 * @example
 * ```
 * class Holder {
 *     target: ref mut i64;
 *     pair: (ref mut i64, i32);
 *     items: slice mut i64;
 *     out: ptr mut i64;
 * }
 *
 * fun f(h: ref Holder) = {
 *     h.target = 1;       # Error, because (1).
 *     let p = h.pair;     # Error, because (1). `p` is a `(ref i64, i32)`
 *     h.items[0] = 1;     # Error, because (2). `h.items` is a `slice i64`.
 *     var c: Holder = h;  # Error, because (3), `c.target` would let us write to what `h` could
 *                         # only read
 *     *h.out = 1;         # Ok, the pointer keeps its own access since it's shallow.
 * }
 * ```
 */

#pragma once

#include "expression_type.hpp"
#include "value_category.hpp"
#include "value_type.hpp"

namespace compiler::tsh {
	/**
	 * @brief How a value of @p type is seen when it is reached through a read-only view (see (2)
	 * in the file's doc comment).
	 *
	 * Every `ref mut` held by value becomes a `ref` and every `slice mut` becomes a `slice`, also
	 * inside tuples, variants, optionals, static arrays and boxes. Pointers are shallow, so they
	 * keep their access.
	 *
	 * Classes cannot be seen as another type, so they stay as they are, because a copy of
	 * such a class out of a read-only view is refused instead. See (3) in the file's doc comment.
	 *
	 * @example
	 * fun foo(r_t: ref (ref mut i64, ptr mut i64)) = {
	 *     let a = r_t._1;  # `a` is a `ref i64`, it was reached through a read-only `ref`.
	 *     let b = r_t._2;  # Pointers are shallow, so `b` is a `ptr mut i64`.
	 * }
	 */
	[[nodiscard]] ValueType<> withReadOnlyRefs(query::Context& ctx, const ValueType<>& type);

	/**
	 * @brief The type @p type with every view in it read-only. Removes the view access of refs,
	 * pointers and slices, also inside tuples, variants, optionals, static arrays and function
	 * types.
	 *
	 * The ViewAccess does not change the layout of the value and we need that in two places:
	 * - When creating layout names with the mangler: if not for that a `slice mut T` and a `slice
	 *   T` would be different structs (because of different mangled names, since one variant
	 *   includes mutable while other doesn't) in LLVM and DVM and would fail the LLVM and DVM type
	 *   check. The same holds for a tuple, a variant or an array holding a view, like `(ptr mut
	 *   i64, i64)` seen as `(ptr i64, i64)`.
	 * - When ordering variant alternatives and checking for duplicates: we make the alternatives
	 *   read-only, so seeing the variant as read-only never changes the order of the alternative
	 *   and the tag.
	 *
	 * @note Functions are still mangled with the view access in consideration.
	 */
	[[nodiscard]] ValueType<> withReadOnlyViews(query::Context& ctx, const ValueType<>& type);

	/**
	 * @brief The type of an expression denoting a place of @p type with the given @p category. If
	 * the place is behind a read-only view, the references held in it are read-only too (see
	 * `withReadOnlyRefs`). Otherwise the type stays as it is.
	 */
	[[nodiscard]] ExpressionType<> placeExpressionType(
		query::Context& ctx, const ValueType<>& type, const ValueCategory& category
	);

	/**
	 * @brief Whether a copy of @p value would take a `ref mut` out of a read-only view (see (3) in
	 * the file's doc comment).
	 */
	[[nodiscard]] bool copiesWriteAccessFromRef(query::Context& ctx, const ExpressionType<>& value);

	/**
	 * @brief The type of the place reached by dereferencing a value of type @p reference, which is
	 * a reference, a box or a pointer.
	 * - The content of a box is as writable as the box.
	 * - The pointee of a reference or a pointer is writable only if the view is writable.
	 */
	[[nodiscard]] ExpressionType<> dereferencedExpressionType(
		query::Context& ctx, const ExpressionType<>& reference
	);
}
