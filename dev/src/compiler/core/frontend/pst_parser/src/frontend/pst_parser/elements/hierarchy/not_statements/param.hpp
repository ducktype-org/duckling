// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../meta.hpp"

namespace pst {
	/**
	 * @brief Declaration of a single function or pattern argument.
	 */
	class Param final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Param, NotStmt, is_let);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(name, IdentifierWrapper);
		NAMED_CHILD(type, UniversalNoBlockExprHolder);
		NAMED_CHILD_OPT(initial, UniversalExprHolder);
		bool is_let = false;

	public:
		explicit Param(LangElementConstructionData state): NotStmt(state) {
			this->element_kind = ElementKind::Param;
		}

		static MBox<Param> parse(LangParserState& state);
		~Param() final = default;
		void     dprint(std::ostream& out) const final;
		HashAlg& addElementDataToStableHash(HashAlg&) const override;

		[[nodiscard]]
		std::string elementType() const override {
			return "Parameter";
		}

		[[nodiscard]]
		AccessMaybeLocked<ExprHolder> getType() const {
			return type.giveMaybeLocked();
		}

		[[nodiscard]]
		AccessMaybeLocked<IdentifierWrapper> getName() const {
			return name.giveMaybeLocked();
		}

		/**
		 * @brief Whether the parameter is declared with `let`.
		 */
		[[nodiscard]]
		bool isLet() const {
			return is_let;
		}

		[[nodiscard]]
		base::Optional<AccessMaybeLocked<UniversalExprHolder>> getValue() const;

		void acceptVisitor(PstVisitor& visitor) const final;
	};
}
