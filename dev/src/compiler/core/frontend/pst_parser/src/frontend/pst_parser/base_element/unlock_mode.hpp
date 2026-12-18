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
	 * single query input, identified by the group hash: the hash of the hashes of all the group
	 * elements. Unlocking any element of a group registers the group as a dependency.
	 *
	 * By default the element type decides: element constructors set Full for statements, code
	 * blocks and expression holders, other elements are Transparent. The parser context can
	 * override it (see UnlockGrouping): a function body is parsed as a single group, so the body
	 * is Full and everything inside it is Transparent. The final mode is set when the unlock groups
	 * are calculated.
	 *
	 * @note A group hash also records the positions of Full children, so adding or removing one
	 * (e.g. a field initializer) changes the group of its parent.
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
}
