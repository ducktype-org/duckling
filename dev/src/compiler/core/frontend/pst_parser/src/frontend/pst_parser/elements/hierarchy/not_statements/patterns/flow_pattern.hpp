// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once
#include "../../meta.hpp"
#include "analysis_pattern.hpp"

namespace pst {
	/**
	 * @brief Represents a flow pattern.
	 */
	class FlowPattern final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(FlowPattern, NotStmt);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(pattern, AnalysisPattern);
		NAMED_CHILD_OPT(as_identifier, IdentifierWrapper);
		NAMED_CHILD_OPT(type_constraint, UniversalNoBlockExprHolder);

	protected:
		HashAlg& addElementDataToStableHash(HashAlg&) const override;

	public:
		explicit FlowPattern(LangElementConstructionData state): NotStmt(state) {
			this->element_kind = ElementKind::FlowPattern;
		}

		~FlowPattern() final = default;

		[[nodiscard]]
		AccessMaybeLocked<AnalysisPattern> getPattern() const {
			return pattern.giveMaybeLocked();
		}

		[[nodiscard]]
		base::Optional<AccessMaybeLocked<IdentifierWrapper>> getAsIdentifier() const {
			return as_identifier.map([](const auto& acc) { return acc.giveMaybeLocked(); });
		}

		[[nodiscard]] base::Optional<AccessMaybeLocked<UniversalNoBlockExprHolder>> getTypeConstraint() const;

		static MBox<FlowPattern> parse(LangParserState& state);
		void                     dprint(std::ostream& out) const final;

		[[nodiscard]] std::string elementType() const override { return "Flow Pattern"; }

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
