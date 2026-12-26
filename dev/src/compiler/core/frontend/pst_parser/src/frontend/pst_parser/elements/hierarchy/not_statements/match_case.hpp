// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once
#include "../meta.hpp"
#include "patterns/flow_pattern.hpp"

#include <ranges>
#include <vector>

namespace pst {
	/**
	 * @brief Single match case for the match expression.
	 */
	class MatchCase final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(MatchCase, NotStmt);
		CLONE_SUBELEMENTS();

	private:
		struct CaseBranch {
			NAMED_CHILD_OPT(condition, UniversalExprHolder);
			NAMED_CHILD(result, UniversalExprHolder);

			/**
			 * @note This method doesn't add all the data from CaseBranch, just the readable data
			 * without accessing.
			 * It is not consistent with intended behavior of addToHash, but It is really useful
			 * because it lets us use the library defined vector hashing
			 */
			friend constexpr void addToHash(
				hashing::hash_algorithm auto& h, const CaseBranch& t
			) noexcept {
				addToHash(h, t.condition.has_value());
			}
		};

		struct CaseBranchView {
			base::Optional<AccessMaybeLocked<UniversalExprHolder>> condition;
			AccessMaybeLocked<UniversalExprHolder>                 result;
		};

		NAMED_CHILD(pattern, FlowPattern);

		/**
		 * @brief Represents all the possible conditions for the case.
		 * For 'cases' with no conditions this vector holds one 'CaseBranch' element with an empty
		 * optional and the result.
		 */
		std::vector<CaseBranch> branches;

	protected:
		HashAlg& addElementDataToStableHash(HashAlg&) const override;

	public:
		explicit MatchCase(LangParserState& state): NotStmt(state) {
			this->element_kind = ElementKind::MatchCase;
		}

		static MBox<MatchCase> parse(LangParserState& state);
		~MatchCase() final = default;

		void dprint(std::ostream& out) const final;

		[[nodiscard]] AccessMaybeLocked<FlowPattern> getPattern() const {
			return pattern.giveMaybeLocked();
		}

		[[nodiscard]] auto getBranches() const {
			auto to_branch_view = [](const CaseBranch& internal) -> CaseBranchView {
				return { .condition = internal.condition.has_value()
				                        ? internal.condition->giveMaybeLocked()
					                    : base::Optional<AccessMaybeLocked<UniversalExprHolder>>{},
				         .result    = internal.result.giveMaybeLocked() };
			};
			return branches | std::views::transform(to_branch_view)
			     | std::ranges::to<std::vector>();
		}

		[[nodiscard]]
		std::string elementType() const override {
			return "Match Case";
		}
	};
}
