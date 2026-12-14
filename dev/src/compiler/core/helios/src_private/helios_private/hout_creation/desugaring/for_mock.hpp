// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/hout/elements/expr.hpp>
#include <helios/hout/origin.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/value_type.hpp>

#include <base/collections/optional.hpp>

#include <query_framework/context/context.hpp>

// @TODO: #2095 Mock `for` loops over `List[T]` and `TemporaryRange` (`n..m`). Remove this file
// and every hook marked with #2095 once `for` loops are done properly.
namespace compiler::helios::desugaring::for_mock {
	/**
	 * @brief The class types a mock `for` can iterate over.
	 */
	enum class MockIterableKind {
		Range,  ///< `TemporaryRange` from `core.temporary_range`, created by `n..m`.
		List,   ///< `List[T]` from `core.containers`, iterated through `length()`/`at()`.
	};

	/**
	 * @brief What a mock `for` iterates over.
	 */
	struct MockIterableInfo final {
		MockIterableKind kind = MockIterableKind::Range;
		tsh::ValueType<> element_type;  ///< The default type of the iterator variable.
	};

	/**
	 * @brief Returns the kind and the element type of @p iterable_type when it is a
	 * `TemporaryRange` or a `List[T]`, an empty optional otherwise. Never logs an error.
	 */
	base::Optional<MockIterableInfo> getMockIterableInfo(
		query::Context& ctx, const tsh::ValueType<>& iterable_type
	);

	/**
	 * @brief What the mock `for` needs from the `for` desugaring.
	 */
	struct MockLoopInput final {
		query::Context&     ctx;
		MockIterableInfo    info;
		tsh::ValueType<>    iterable_type;
		bool                collection_is_l_value;
		code::ElementOrigin iterable_origin;
		Box<code::Expr>     iterable_reusable;    ///< The owner of the `ReusableExpr`.
		Box<code::Expr>     collection_next_use;  ///< Every later read of the iterable.
		SymID               index_sym;
	};

	/**
	 * @brief The per-kind pieces of a desugared `for`: the first index, the length and the
	 * element at `__index` (before it is coerced to the iterator type).
	 */
	struct MockLoopParts final {
		Box<code::Expr> index_start;
		Box<code::Expr> length;
		Box<code::Expr> raw_element;
	};

	/**
	 * @brief Builds the loop pieces for a `TemporaryRange` or a `List`. Logs an error and returns
	 * an empty optional when the standard library types don't have the expected members, or the
	 * `List` element can't be copied.
	 *
	 * A range `for (i in n..m)` reads both bounds once, the iterator is a copy of the index:
	 * ```
	 * var __index : i64 = [tmp](n..m).start;
	 * let __len : i64 = [reuse].end;
	 * while (__index < __len) { var i : i64 = __index; ... }
	 * ```
	 *
	 * A `List[T]` calls `length()` once and copies every element out of `at()`:
	 * ```
	 * var __index : i64 = 0;
	 * let __len : i64 = length([tmp](refof(list)));
	 * while (__index < __len) { var x : T = copy(deref(at([reuse], __index))); ... }
	 * ```
	 */
	base::Optional<MockLoopParts> buildMockLoopParts(MockLoopInput input);
}
