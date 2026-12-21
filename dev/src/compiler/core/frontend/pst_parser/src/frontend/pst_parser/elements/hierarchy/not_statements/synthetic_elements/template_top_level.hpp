// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../../meta.hpp"
#include "template_expansion_assignment.hpp"

namespace pst {
	/**
	 * @brief Special top-level element for instantiated templates.
	 */
	class TemplateTopLevel final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(TemplateTopLevel, NotStmt);
		CLONE_SUBELEMENTS();

	protected:
		std::vector<AccessInternalAnonymous<TemplateExpansionAssignment>> assignments;
		NAMED_CHILD(stmt, Stmt);

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

		friend class ElementSynthesizer;

	public:
		TemplateTopLevel(LangElementConstructionData data): NotStmt(data) {
			this->element_kind = ElementKind::TemplateTopLevel;
		}

		void dprint(std::ostream& out) const final;
		~TemplateTopLevel() final = default;

		[[nodiscard]]
		usize numberOfAssignments() const {
			return assignments.size();
		}

		[[nodiscard]]
		AccessMaybeLocked<TemplateExpansionAssignment> getAssignmentByIndex(usize index) const {
			return assignments[index].giveMaybeLocked();
		}

		[[nodiscard]]
		AccessMaybeLocked<Stmt> getStmt() const {
			return stmt.giveMaybeLocked();
		}

		[[nodiscard]]
		std::string elementType() const override {
			return "Template Top Level";
		}
	};
}
