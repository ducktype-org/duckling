// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "unlock_mode.hpp"

#include <cstdint>
#include <string_view>

namespace pst {
	class LangElement;

	/**
	 * Unlock grouping: which input PST elements are roots of unlock groups (see UnlockMode).
	 *
	 * Parsing knows nothing about groups: every element is a GroupRoot after parsing. Right after
	 * parsing (and hashing), LangElement::calcUnlockGroups walks the tree, passing down the scope
	 * below, and sets the mode of every element with decideUnlockMode.
	 *
	 * By default the element type decides: statements, code blocks and expression holders are
	 * roots, other elements join the group of their parent. A function body is a single group:
	 * its outermost element is a root and everything inside joins it, until an element below
	 * starts a single group of its own again (e.g. a nested function body).
	 */
	enum class UnlockGroupScope : uint8_t {
		TreeRoot,          ///< The element is the root of the tree.
		ByElementType,     ///< The element type decides.
		SingleGroupStart,  ///< The element starts a single group (e.g. a function body).
		SingleGroup,       ///< Inside a single group: the element joins it.
	};

	/**
	 * @brief The unlock mode of an input PST element in the given scope. The only place that
	 * decides it.
	 */
	[[nodiscard]]
	UnlockMode decideUnlockMode(const LangElement& element, UnlockGroupScope scope);

	/**
	 * @brief The scope of a child of the given element.
	 * @param child_name - name of the child field, empty for unnamed children.
	 */
	[[nodiscard]]
	UnlockGroupScope childUnlockGroupScope(
		const LangElement& parent, UnlockGroupScope parent_scope, std::string_view child_name
	);
}
