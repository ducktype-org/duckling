// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../lists/parameter_list.hpp"
#include "../meta.hpp"
#include "../not_statements/code_block_or_expr.hpp"
#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Class method element.
	 */
	class Method final: public Stmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Method, Stmt, operator_fixity, is_mut);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(name, IdentifierWrapper);
		NAMED_CHILD(params, ParamList);
		NAMED_CHILD_OPT(ret, CommaNoBlockExprHolder);
		NAMED_CHILD(body, CodeBlockOrExpr);
		OperatorFixity operator_fixity = OperatorFixity::None;
		bool           is_mut          = false;

		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		STMT_CHILD_CONSTRUCTOR(Method, ElementKind::ClassMethod);
		PARSE_DECL();

		~Method() override = default;
		void dprint(std::ostream& out) const final;

		[[nodiscard]]
		std::string elementType() const override {
			return "Class Method";
		}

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

		/**
		 * @brief Whether the method is declared with `mut fun`, so `self` is mutable.
		 */
		[[nodiscard]]
		bool isMut() const {
			return is_mut;
		}

		[[nodiscard]]
		base::Optional<AccessMaybeLocked<ExprHolder>> getRet() const;

		[[nodiscard]]
		AccessMaybeLocked<CodeBlockOrStmt> getBody() const {
			return body.giveMaybeLocked();
		}

		[[nodiscard]]
		DeclKind isDeclaration() const final {
			return DeclKind::Symbol;
		}

		[[nodiscard]]
		base::Optional<AccessLocked<IdentifierWrapper>> getDeclSymbolIdentifier() const final {
			return getName();
		}

		[[nodiscard]]
		bool trailingSemicolon() override {
			return false;
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
