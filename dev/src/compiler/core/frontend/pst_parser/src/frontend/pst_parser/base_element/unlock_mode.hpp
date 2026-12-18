// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <cstdint>

namespace pst {
	/**
	 * @brief Describes what `AccessLocked::unlock` of a PST element reports to the query framework.
	 *
	 * PST elements are grouped into "unlock groups": a group is a `Full` element together with all
	 * its `Transparent` descendants (the sub-tree cut at other `Full` elements). Each group is a
	 * single query input, identified by the hash of its root: the root hash is signed with the
	 * hashes of all the group elements, so it changes whenever any element of the group changes.
	 * Hashes of Transparent elements are not signed. Unlocking any element of a group registers
	 * the root hash as a dependency.
	 *
	 * The mode of an input PST element is decided in one place, LangElement::decideUnlockMode,
	 * when the unlock groups are calculated: the root is Full, then the parser context decides
	 * (see UnlockGrouping). By default statements, code blocks and expression holders are Full and
	 * other elements are Transparent; in a single group scope (function bodies) only the outermost
	 * element is Full.
	 *
	 * @note A root hash also records the positions of Full children (but not their hashes), so
	 * adding or removing one (e.g. a field initializer) changes the group of its parent, while
	 * editing inside a child group (e.g. a function body) does not.
	 */
	enum class UnlockMode : uint8_t {
		/**
		 * The element is the root of an unlock group: unlocking it registers its group as a PST
		 * access side input. The root of every input PST is Full.
		 */
		Full,

		/**
		 * The element belongs to the unlock group of its nearest Full ancestor: unlocking it
		 * registers that group.
		 */
		Transparent,

		/**
		 * The element belongs to a generated PST (macro expansion, baked template).
		 *
		 * Generated PSTs never exist in source files, so they can't be inputs of incremental
		 * compilation. Their content is fully determined by the query that generated them (all
		 * elements are signed with the hash of the whole generated tree), so unlocking them is a
		 * no-op. The dependency is carried by the generating query (and by query keys built from
		 * the signed hashes).
		 */
		Generated,
	};

	/**
	 * @brief Whether unlocking an element registers its unlock group as a query input.
	 */
	constexpr bool registersUnlockGroup(UnlockMode mode) { return mode != UnlockMode::Generated; }

	/**
	 * @brief Whether unlocking an element is covered by unlocking its parent: a Transparent element
	 * belongs to the group of its parent, unlocking a Generated element does nothing. Only a Full
	 * element adds a new dependency.
	 */
	constexpr bool isCoveredByParentUnlock(UnlockMode mode) { return mode != UnlockMode::Full; }
}
