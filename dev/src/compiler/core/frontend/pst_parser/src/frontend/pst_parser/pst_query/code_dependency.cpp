// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "code_dependency.hpp"

#include "../base_element/lang_parser_element.hpp"
#include "pst_access_side_input.hpp"

#include <diagnostic/location.hpp>
#include <query_framework/context/context.hpp>

#include <ranges>
#include <set>

namespace pst {

	namespace {
		/**
		 * @brief All elements of the unlock group rooted at `root`: the root and all its
		 * GroupSubElement descendants, not crossing other group roots.
		 */
		std::vector<CRef<LangElement>> collectUnlockGroupElements(CRef<LangElement> root) {
			std::vector<CRef<LangElement>> out{ root };
			for (usize i = 0; i < out.size(); i++) {
				for (const auto& child: out[i]->viewChildren()) {
					auto el = child.illegalAccess();
					if (el.has_value() && el.value()->getUnlockMode() == UnlockMode::GroupSubElement)
						out.push_back(&*el.value());
				}
			}
			return out;
		}

		class TokenLtComparisonFunctor {
		public:
			bool operator()(CRef<lexer::Token> one, CRef<lexer::Token> other) const {
				return one->getPosition() < other->getPosition();
			}
		};

		/**
		 * @brief Common function for getting a list of tokens that a query depends on.
		 */
		auto viewDependentTokens(query::internal::NodeID id) {
			using namespace std::views;

			auto nodes = query::Context::getState().getGraph().getNodeDepsFiltered(
				id, internal::PSTAccessSideInput::getID()
			);

			static auto file_location = [](CRef<lexer::Token> tok) {
				return tok->getPosition().getLocationType() == dia::LocationType::FileLocationType;
			};

			// A PST access side input is keyed by the hash of an unlock group root (see
			// UnlockMode), the dependency covers all tokens of the group.
			std::vector<CRef<lexer::Token>> out;
			for (auto node: nodes) {
				auto el = LangElement::getByStableHash(node.hash.val).illegalAccess();
				if (!el.has_value()) continue;

				std::vector<CRef<LangElement>> elements{ &*el.value() };
				if (el.value()->isUnlockGroupRoot())
					elements = collectUnlockGroupElements(&*el.value());

				for (auto element: elements)
					for (auto tok: element->viewTokens())
						if (file_location(tok)) out.push_back(tok);
			}
			return out;
		}
	}

	std::vector<dia::SourcePosition> queryPositionDependencies(query::internal::NodeID id) {
		using namespace std::views;

		static auto get_token_pos = [](CRef<lexer::Token> tok) { return tok->getPosition(); };

		std::cout << "Querying position dependencies for node id: " << id.q_id.asInt() << "\n";

		auto x = viewDependentTokens(id) | transform(get_token_pos);

		std::cout << "Found " << std::ranges::distance(x) << " token positions\n";

		// Merge the overlapping/adjacent positions
		// Might be made into a separate function in the future.

		std::set<dia::SourcePosition> positions;
		for (auto el: x) positions.insert(el);

		std::cout << "After unique: " << positions.size() << " token positions\n";

		if (positions.size() == 0) return {};
		dia::SourcePosition              cur = *positions.begin();
		std::vector<dia::SourcePosition> merged_positions;
		for (auto pos: positions | drop(1)) {
			if (cur.getLocation()->getSourceFile() != pos.getLocation()->getSourceFile()
			    || cur.getEnd() + 1 < pos.getStart()) {
				merged_positions.push_back(cur);
				cur = pos;
				continue;
			}
			if (pos.getEnd() <= cur.getEnd() || cur.isFileEnd()) continue;
			cur = dia::SourcePosition(cur, pos.getEnd());
		}
		merged_positions.push_back(cur);
		std::cout << "After merging: " << merged_positions.size() << " source positions\n";

		return merged_positions;
	}

	std::vector<CRef<lexer::Token>> queryTokenDependencies(query::internal::NodeID id) {
		using namespace std::views;

		auto x = viewDependentTokens(id);

		// Remove repeating tokens

		std::set<CRef<lexer::Token>, TokenLtComparisonFunctor> positions;
		for (auto el: x) positions.insert(el);

		return { positions.begin(), positions.end() };
	}
}
