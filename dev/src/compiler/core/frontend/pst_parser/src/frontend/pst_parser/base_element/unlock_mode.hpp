// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <cstdint>

namespace pst {
	/**
	 * @brief The place of an input PST element in its unlock group, i.e. what
	 * `AccessLocked::unlock` of the element reports to the query framework.
	 *
	 * PST elements are grouped into "unlock groups": a group is a GroupRoot element together with
	 * all its GroupSubElement descendants (the sub-tree cut at other roots). Each group is a single
	 * query input. Every element of a group is signed with the group hash (the hashes of all the
	 * group elements), so element hashes, and query keys built from them, change whenever anything
	 * in the group changes. Unlocking any element of a group registers the hash of the group root.
	 *
	 * Which elements are roots is decided right after parsing, in unlock_grouping.hpp.
	 *
	 * @note A group hash also records the positions of child roots (but not their hashes), so
	 * adding or removing one (e.g. a field initializer) changes the group of its parent, while
	 * editing inside a child group (e.g. a function body) does not.
	 * @note Elements of generated PSTs (LangElement::isGenerated) are not in any group.
	 */
	enum class UnlockMode : uint8_t {
		/**
		 * The element is the root of an unlock group: unlocking it registers its hash as a PST
		 * access side input. The default, and always the mode of the root of an input PST.
		 */
		GroupRoot,

		/**
		 * The element belongs to the unlock group of its nearest GroupRoot ancestor: unlocking it
		 * registers the hash of that root.
		 */
		GroupSubElement,
	};
}
