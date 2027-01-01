// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../meta.hpp"
#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Class field element.
	 */
	class Field final: public Stmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Field, Stmt, is_let);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(name, IdentifierWrapper);
		NAMED_CHILD(type, CommaNoBlockExprHolder);
		NAMED_CHILD_OPT(init, CommaExprHolder);
		bool is_let = false;

		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		STMT_CHILD_CONSTRUCTOR(Field, ElementKind::ClassField);
		PARSE_DECL();

		~Field() override = default;
		void dprint(std::ostream& out) const final;

		[[nodiscard]]
		std::string elementType() const override {
			return "Class Field";
		}

		[[nodiscard]]
		AccessMaybeLocked<IdentifierWrapper> getName() const {
			return name.giveMaybeLocked();
		}

		[[nodiscard]]
		AccessMaybeLocked<ExprHolder> getType() const {
			return type.giveMaybeLocked();
		}

		/**
		 * @brief Whether the field is declared with `let`.
		 */
		[[nodiscard]]
		bool isLet() const {
			return is_let;
		}

		[[nodiscard]]
		base::Optional<AccessMaybeLocked<ExprHolder>> getInit() const {
			if (init.has_value()) return { init.value().giveMaybeLocked() };
			return {};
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
			return true;
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
