// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "preamble.hpp"

namespace pst {
	/**
	 * @brief Block declaration
	 */
	class Block final: public CodeDecl {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(Block, CodeDecl);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD_OPT(name, IdentifierWrapper);
		NAMED_CHILD(code_block, CodeBlock);

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		explicit Block(LangElementConstructionData state): CodeDecl(state) {
			element_kind = ElementKind::Block;
		}

		static MBox<Block> parse(LangParserState& state);
		~Block() final = default;
		void dprint(std::ostream& out) const final;

		[[nodiscard]]
		std::string elementType() const override {
			return "Block";
		}

		[[nodiscard]] pst::AccessMaybeLocked<CodeBlock> getCodeBlock() const {
			return code_block.giveMaybeLocked();
		}

		[[nodiscard]]
		DeclKind isDeclaration() const final {
			return (name.has_value() ? DeclKind::Symbol : DeclKind::None);
		}

		[[nodiscard]]
		base::Optional<AccessLocked<IdentifierWrapper>> getDeclSymbolIdentifier() const final {
			return name.map([](const auto& x) { return x.give(); });
		}

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
