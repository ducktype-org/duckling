// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../not_statements/code_block_or_expr.hpp"
#include "../not_statements/param.hpp"
#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Pattern declaration.
	 */
	class Pattern final: public Decl {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Pattern, Decl);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(name, IdentifierWrapper);
		NAMED_CHILD(param, Param);
		NAMED_CHILD_OPT(ret, CommaNoBlockExprHolder);
		NAMED_CHILD(body, CodeBlockOrExpr);

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		DECL_CHILD_CONSTRUCTOR(Pattern, ElementKind::Pattern);

		[[nodiscard]]
		AccessMaybeLocked<IdentifierWrapper> getName() const {
			return name.giveMaybeLocked();
		}

		[[nodiscard]]
		AccessMaybeLocked<Param> getParam() const {
			return param.giveMaybeLocked();
		}

		/**
		 * @note Optional of MCRef here is intentional
		 */
		[[nodiscard]]
		base::Optional<AccessMaybeLocked<ExprHolder>> getRet() const {
			return ret.map([](const auto& v) -> AccessMaybeLocked<ExprHolder> {
				return v.giveMaybeLocked();
			});
		}

		[[nodiscard]]
		AccessMaybeLocked<CodeBlockOrStmt> getBody() const {
			return body.giveMaybeLocked();
		}

		static MBox<Pattern> parse(LangParserState& state);
		void                 dprint(std::ostream& out) const final;
		~Pattern() final = default;

		[[nodiscard]]
		std::string elementType() const override {
			return "Pattern";
		}

		[[nodiscard]]
		base::Optional<AccessLocked<IdentifierWrapper>> getDeclSymbolIdentifier() const override {
			return getName();
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
