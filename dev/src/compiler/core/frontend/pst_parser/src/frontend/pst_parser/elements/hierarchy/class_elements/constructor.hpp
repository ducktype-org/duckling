// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../lists/parameter_list.hpp"
#include "class_special.hpp"
#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Class constructor element.
	 */
	class Constructor final: public ClassSpecial {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Constructor, ClassSpecial);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD_OPT(ident, IdentifierWrapper);  ///< If no value it's "create" is implied
		NAMED_CHILD(params, ParamList);
		NAMED_CHILD(body, CodeBlock);

	public:
		CLASS_STMT_SPEC_CONSTRUCTOR(Constructor);
		PARSE_DECL();

		~Constructor() override = default;
		void dprint(std::ostream& out) const final;

		[[nodiscard]]
		std::string elementType() const override {
			return "Class Constructor";
		}

		[[nodiscard]]
		base::Optional<AccessMaybeLocked<IdentifierWrapper>> getIdentifier() const {
			return ident.map([](const auto& acc) { return acc.giveMaybeLocked(); });
		}

		[[nodiscard]]
		base::Optional<base::StrID> getInternalSymbolName() const final {
			if (ident)
				return ident->internal()->unwrap();
			else
				return base::StrID("create");
		}

		[[nodiscard]]
		base::Optional<AccessLocked<IdentifierWrapper>> getDeclSymbolIdentifier() const final {
			return ident.map([](const auto& acc) { return acc.give(); });
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
