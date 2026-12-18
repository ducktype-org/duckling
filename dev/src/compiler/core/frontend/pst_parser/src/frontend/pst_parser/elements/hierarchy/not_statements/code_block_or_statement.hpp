// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../meta.hpp"
#include "code_block.hpp"

#include <base/extend_cpp/variant_match.hpp>

namespace pst {
	class CodeBlockOrStmtIterator;

	/**
	 * @brief Code Block or Statement.
	 */
	class CodeBlockOrStmt: public NotStmt {
	public:
		ELEMENT_CLONE_DECL(CodeBlockOrStmt);

	private:
		THIS_CLASS(CodeBlockOrStmt);
		PARENT_CLASS(NotStmt);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD_OPT(stmt, Stmt);
		NAMED_CHILD_OPT(code_block, CodeBlock);

	public:
		enum class Type { SingleStmt, CodeBlock };

		explicit CodeBlockOrStmt(LangElementConstructionData state): NotStmt(state) {
			this->element_kind = ElementKind::CodeBlockOrStmt;
		}

		[[nodiscard]]
		bool startsUnlockGroupByType() const final {
			return true;
		}

		void     dprint(std::ostream& out) const final;
		HashAlg& addElementDataToStableHash(HashAlg&) const override;

		[[nodiscard]]
		Type getType() const;

		/**
		 * @brief Get the stored statement. Panics if is in code block state.
		 */
		[[nodiscard]]
		AccessMaybeLocked<Stmt> getStmt() const;

		/**
		 * @brief Get the stored code block. Panics if is in stmt state.
		 */
		[[nodiscard]]
		AccessMaybeLocked<CodeBlock> getCodeBlock() const;

		[[nodiscard]]
		std::string elementType() const override {
			return "Code Block or Statement";
		}

		[[nodiscard]]
		bool isStatementAggregate() const final {
			return true;
		}
	};
}
