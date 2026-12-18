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
	 * ByElementType - The element type decides: statements, code blocks and expression holders
	 * start new groups, other elements join the group of their parent.
	 * SingleGroup - All elements form one group, whatever their types. The outermost element
	 * parsed in this context is the group root. Used for function bodies, so a whole body is one
	 * query input.
	 */
	enum class UnlockGrouping : uint8_t {
		ByElementType,
		SingleGroup,
	};
}
