// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../lists/parameter_list.hpp"
#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Function declaration
	 */
	class FunDecl final: public Decl {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(FunDecl, Decl, operator_fixity);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(name, IdentifierWrapper);
		NAMED_CHILD(params, ParamList);
		NAMED_CHILD_OPT(ret, CommaNoBlockExprHolder);
		OperatorFixity operator_fixity = OperatorFixity::None;

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		DECL_CHILD_CONSTRUCTOR(FunDecl, ElementKind::FunDecl);

		[[nodiscard]]
		AccessMaybeLocked<IdentifierWrapper> getName() const {
			return name.giveMaybeLocked();
		}

		[[nodiscard]]
		AccessMaybeLocked<ParamList> getParams() const {
			return params.giveMaybeLocked();
		}

		[[nodiscard]]
		OperatorFixity getOperatorFixity() const {
			return operator_fixity;
		}

		bool trailingSemicolon() override { return true; }

		/**
		 * @note Optional of MCRef here is intentional
		 */
		[[nodiscard]]
		base::Optional<AccessMaybeLocked<ExprHolder>> getRet() const;

		static MBox<FunDecl> parse(LangParserState& state);
		void                 dprint(std::ostream& out) const final;
		~FunDecl() final = default;

		[[nodiscard]]
		std::string elementType() const override {
			return "Function";
		}

		[[nodiscard]]
		base::Optional<AccessLocked<IdentifierWrapper>> getDeclSymbolIdentifier() const final {
			return getName();
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
