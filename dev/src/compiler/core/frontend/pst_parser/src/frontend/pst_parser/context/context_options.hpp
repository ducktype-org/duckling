// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <cstdint>

namespace pst {
	/**
	 * @brief Type of ordering in a code block and top level
	 *
	 * Relevant for some behaviors, for example path to node as different blocks can be ordered
	 * like in a function or more unordered like in the global scope. Undefined is just a
	 * default that will cause an error if another type is not set.
	 *
	 * Unordered - Statements that declare the different symbols, statements that don't declare
	 * symbols and transparent statements have separate orders. Ordered - Order of statements is
	 * as one list. Undefined - Illegal default state.
	 */
	enum class BlockOrderType {
		Unordered,
		Ordered,
		Undefined,
	};

	/**
	 * @brief Current statement context, used to choose Statement choice
	 *
	 * Normal - Statements in normal context (expressions, namespaces, ...).
	 * Class - Statements in class context (methods, fields, ...).
	 * Undefined - Illegal default state.
	 */
	enum class StmtContext {
		Normal,
		Class,
		Undefined,
	};

	/**
	 * @brief How elements parsed in a context are split into unlock groups (see UnlockMode).
	 *
	 * By default the element type decides: statements, code blocks and expression holders start
	 * new groups, other elements join the group of their parent.
	 *
	 * A parse site can open a single group scope (LangParserState::startUnlockGroup): all elements
	 * parsed in it form one group, whatever their types, and the outermost of them is the group
	 * root. Function bodies do it, so a whole body is one query input. Each scope has its own id,
	 * so a scope opened inside another one (e.g. by a lambda inside a body) starts a new group.
	 */
	struct UnlockGrouping {
		uint64_t single_group_id = 0;  ///< 0 - grouping by element type, otherwise the scope id

		[[nodiscard]]
		static constexpr UnlockGrouping byElementType() {
			return {};
		}

		[[nodiscard]]
		constexpr bool isSingleGroup() const {
			return single_group_id != 0;
		}

		constexpr bool operator==(const UnlockGrouping&) const = default;
	};
}
