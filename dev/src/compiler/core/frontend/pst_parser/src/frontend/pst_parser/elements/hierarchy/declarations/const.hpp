// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Const compile time variable declaration.
	 */
	class Const final: public Decl {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Const, Decl);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(name, IdentifierWrapper);
		NAMED_CHILD_OPT(type, CommaNoBlockExprHolder);
		NAMED_CHILD_OPT(value, CommaExprHolder);

		template<typename T, lang_def::Keyword key>
		friend MBox<T> parseVariableTemplate(pst::LangParserState& state);

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		DECL_CHILD_CONSTRUCTOR(Const, ElementKind::Const);
		static MBox<Const> parse(LangParserState& state);

		[[nodiscard]]
		AccessMaybeLocked<IdentifierWrapper> getName() const {
			return name.giveMaybeLocked();
		}

		bool trailingSemicolon() override;

		[[nodiscard]]
		base::Optional<AccessMaybeLocked<ExprHolder>> getType() const {
			if (type.has_value()) return { type.value().giveMaybeLocked() };
			return {};
		}

		[[nodiscard]]
		base::Optional<AccessMaybeLocked<ExprHolder>> getValue() const {
			if (value.has_value()) return { value.value().giveMaybeLocked() };
			return {};
		}

		[[nodiscard]]
		base::Optional<AccessLocked<IdentifierWrapper>> getDeclSymbolIdentifier() const final {
			return getName();
		}

		~Const() final = default;
		void dprint(std::ostream& out) const final;

		void acceptVisitor(PstVisitor& visitor) const override;

		[[nodiscard]]
		std::string elementType() const override {
			return "Const";
		}
	};
}
