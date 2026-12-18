// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "unlock_grouping.hpp"

#include "lang_parser_element.hpp"

#include <base/extend_cpp/variant_match.hpp>

#include <atomic>

namespace pst {
	namespace unlock_grouping {
		SingleGroup SingleGroup::start() {
			// The id only has to differ from ids of other groups in the same tree. A global counter
			// keeps it unique also when trees parsed by different states are combined.
			static std::atomic<uint64_t> next_id = 1;
			return { .id = next_id.fetch_add(1, std::memory_order_relaxed) };
		}
	}

	namespace {
		/**
		 * @brief Element types that start new groups when grouping by element type.
		 */
		bool startsGroupByType(const LangElement& element) {
			if (element.isStatement()) return true;
			switch (element.getElementKind()) {
			case ElementKind::CodeBlock:
			case ElementKind::CodeBlockOrStmt:
			case ElementKind::ExprHolder:
				return true;
			default:
				return false;
			}
		}

		/**
		 * @brief Whether the element continues the single group of its parent.
		 */
		bool continuesParentGroup(
			const unlock_grouping::SingleGroup& group, const UnlockGrouping& parent_grouping
		) {
			const auto* parent_group = std::get_if<unlock_grouping::SingleGroup>(&parent_grouping);
			return parent_group != nullptr && *parent_group == group;
		}
	}

	UnlockMode decideUnlockMode(
		const LangElement& element, const base::Optional<UnlockGrouping>& parent_grouping
	) {
		// The root of a tree always starts a group.
		if (!parent_grouping) return UnlockMode::Full;

		variant_match(element.getUnlockGrouping()) {
			variant_case(unlock_grouping::ByElementType, by_type) {
				return startsGroupByType(element) ? UnlockMode::Full : UnlockMode::Transparent;
			}
			variant_case(unlock_grouping::SingleGroup, group) {
				return continuesParentGroup(group, parent_grouping.value())
				         ? UnlockMode::Transparent
				         : UnlockMode::Full;
			}
		}
		CORE_UNREACHABLE();
	}
}
