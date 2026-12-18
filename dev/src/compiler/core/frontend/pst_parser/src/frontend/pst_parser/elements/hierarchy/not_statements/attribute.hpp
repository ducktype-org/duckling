// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../lists/attribute_arg_list.hpp"
#include "../meta.hpp"

namespace pst {
	/**
	 * @brief Attribute element, can be before any statement.
	 */
	class Attribute final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Attribute, NotStmt);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(name, DottedName);
		NAMED_CHILD(args, AtrArgList);

	public:
		explicit Attribute(LangParserState& state): NotStmt(state) {
			this->element_kind = ElementKind::Attribute;
		}

		static MBox<Attribute> parse(LangParserState& state);
		~Attribute() final = default;

		[[nodiscard]]
		auto getName() const {
			return name.giveMaybeLocked();
		}

		/**
		 * @brief Whether the attribute has an argument list, e.g. `@builtin("x")` vs `@builtin`.
		 */
		[[nodiscard]]
		bool hasArgs() const {
			return static_cast<bool>(args.internal());
		}

		/**
		 * @brief Argument list of the attribute. Only valid when hasArgs() is true.
		 */
		[[nodiscard]]
		auto getArgs() const {
			return args.giveMaybeLocked();
		}

		void     dprint(std::ostream& out) const final;
		HashAlg& addElementDataToStableHash(HashAlg&) const override;

		[[nodiscard]]
		std::string elementType() const override {
			return "Attribute";
		}
	};
}
