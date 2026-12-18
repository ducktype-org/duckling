// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "unlock_mode.hpp"

#include <cstdint>

namespace pst {
	class LangElement;

	/**
	 * Unlock grouping: how input PST elements are split into unlock groups (see UnlockMode).
	 *
	 * An element belongs to the group of its nearest ancestor that started a group. By default
	 * the element type decides which elements start groups: statements, code blocks and
	 * expression holders. Any element can also start a group of its own (UnlockGroupStart),
	 * e.g. a function marks its body: then the whole sub-tree is one group, whatever the element
	 * types inside are, until an element below starts a group of its own again (e.g. a nested
	 * function body).
	 */

	/**
	 * @brief Whether an element starts a group of its own, set by the element type or by the
	 * parent element while parsing (LangElement::startUnlockGroup).
	 */
	enum class UnlockGroupStart : uint8_t {
		None,         ///< The surroundings decide, see UnlockGroupScope.
		SingleGroup,  ///< The element is a group root, its whole sub-tree is one group.
	};

	/**
	 * @brief Where an element is, passed down while the unlock groups are calculated.
	 */
	enum class UnlockGroupScope : uint8_t {
		TreeRoot,       ///< The element is the root of the tree.
		ByElementType,  ///< Not inside a single group: the element type decides.
		SingleGroup,    ///< Inside a single group: the element joins it.
	};

	/**
	 * @brief The unlock mode of an input PST element. The only place that decides it.
	 */
	[[nodiscard]]
	UnlockMode decideUnlockMode(const LangElement& element, UnlockGroupScope scope);

	/**
	 * @brief The scope of the children of an element in the given scope.
	 */
	[[nodiscard]]
	UnlockGroupScope childUnlockGroupScope(const LangElement& element, UnlockGroupScope scope);
}
