// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../lists/parameter_list.hpp"
#include "../not_statements/code_block_or_expr.hpp"
#include "class_special.hpp"
#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Class copy constructor element.
	 */
	class CopyConstructor final: public ClassSpecial {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(CopyConstructor, ClassSpecial);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(params, ParamList);
		NAMED_CHILD(body, CodeBlockOrExpr);  // Only expression allowed as statement

	public:
		CLASS_STMT_SPEC_CONSTRUCTOR(CopyConstructor);
		PARSE_DECL();

		~CopyConstructor() override = default;
		void dprint(std::ostream& out) const final;

		[[nodiscard]]
		AccessMaybeLocked<ParamList> getParams() const {
			return params.giveMaybeLocked();
		}

		[[nodiscard]]
		AccessMaybeLocked<CodeBlockOrStmt> getBody() const {
			return body.giveMaybeLocked();
		}

		[[nodiscard]]
		std::string elementType() const override {
			return "Copy Constructor";
		}

		[[nodiscard]]
		base::Optional<base::StrID> getInternalSymbolName() const final {
			return base::StrID("copy");
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
