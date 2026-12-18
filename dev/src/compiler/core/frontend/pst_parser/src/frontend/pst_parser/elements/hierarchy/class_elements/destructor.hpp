// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "class_special.hpp"
#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Class destructor element.
	 */
	class Destructor final: public ClassSpecial {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Destructor, ClassSpecial);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(body, CodeBlock);

	public:
		CLASS_STMT_SPEC_CONSTRUCTOR(Destructor);
		PARSE_DECL();

		~Destructor() override = default;
		void dprint(std::ostream& out) const final;

		[[nodiscard]]
		AccessMaybeLocked<CodeBlock> getBody() const {
			return body.giveMaybeLocked();
		}

		[[nodiscard]]
		std::string elementType() const override {
			return "Class Destructor";
		}

		[[nodiscard]]
		base::Optional<base::StrID> getInternalSymbolName() const final {
			return base::StrID("destroy");
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
