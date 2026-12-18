// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../lists/parameter_list.hpp"
#include "../meta.hpp"

namespace pst {
	/**
	 * @brief Template declaration - the template:{} prefix of the template statement.
	 */
	class TemplateDecl final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(TemplateDecl, NotStmt);
		CLONE_SUBELEMENTS();

	protected:
		// @TODO: #3042 Probably change this from `()` syntax to `{}` or `[]` syntax
		NAMED_CHILD(params, ParamList);

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		explicit TemplateDecl(LangElementConstructionData state): NotStmt(state) {
			this->element_kind = ElementKind::TemplateDecl;
		}

		[[nodiscard]]
		AccessMaybeLocked<ParamList> getParams() const {
			return params.giveMaybeLocked();
		}

		bool trailingSemicolon() override { return false; }

		static MBox<TemplateDecl> parse(LangParserState& state);
		void                      dprint(std::ostream& out) const final;
		~TemplateDecl() final = default;

		[[nodiscard]]
		std::string elementType() const override {
			return "Template Declaration";
		}
	};
}
