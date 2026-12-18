// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "unlock_mode.hpp"

#include <base/collections/optional.hpp>

#include <cstdint>
#include <variant>

namespace pst {
	class LangElement;

	/**
	 * Unlock grouping: how input PST elements are split into unlock groups (see UnlockMode).
	 *
	 * It works in two steps, and this file holds both:
	 * 1. While parsing, a parse site states how the elements it parses are grouped, by setting an
	 *    UnlockGrouping in the parser context (LangParserState::startUnlockGroup,
	 *    LangParserState::groupUnlockByElementType). Every element stores the grouping of the
	 *    context it was parsed in. This is only data, nothing is decided yet.
	 * 2. After the whole tree is parsed and hashed, decideUnlockMode turns the grouping of an
	 *    element and of its parent into the element's UnlockMode. It is done after parsing,
	 *    because whether an element is the outermost one of a group depends on its parent, which
	 *    is only known then.
	 */
	namespace unlock_grouping {
		/**
		 * @brief The element type decides: statements, code blocks and expression holders start
		 * new groups, other elements join the group of their parent. The default.
		 */
		struct ByElementType final {
			constexpr bool operator==(const ByElementType&) const = default;
		};

		/**
		 * @brief All elements parsed with the same SingleGroup form one group, whatever their
		 * types; the outermost of them is the group root. Used for function bodies, so a whole
		 * body is one query input. Each started group has its own id, so a group started inside
		 * another one (e.g. by a lambda inside a body) is a separate group.
		 */
		struct SingleGroup final {
			uint64_t id;

			/**
			 * @brief A new group, different from all groups started before.
			 */
			[[nodiscard]]
			static SingleGroup start();

			constexpr bool operator==(const SingleGroup&) const = default;
		};
	}

	using UnlockGrouping
	    = std::variant<unlock_grouping::ByElementType, unlock_grouping::SingleGroup>;

	/**
	 * @brief The unlock mode of an input PST element (step 2 above). The only place that decides
	 * it.
	 * @param parent_grouping - the grouping of the parent, empty for the root of the tree.
	 */
	[[nodiscard]]
	UnlockMode decideUnlockMode(
		const LangElement& element, const base::Optional<UnlockGrouping>& parent_grouping
	);
}
