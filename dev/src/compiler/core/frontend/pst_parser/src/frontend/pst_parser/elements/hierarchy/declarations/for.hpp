// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "preamble.hpp"

#include <base/collections/optional.hpp>

namespace pst {
	class ForIteration final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(ForIteration, NotStmt, is_let);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD(iterator, IdentifierWrapper);
		NAMED_CHILD(type, ForTypeExprHolder);
		NAMED_CHILD(iterable, CommaExprHolder);
		bool is_let = false;

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		explicit ForIteration(LangElementConstructionData state): NotStmt(state) {
			element_kind = ElementKind::ForIteration;
		}

		static MBox<ForIteration> parse(LangParserState& state);
		void                      dprint(std::ostream& out) const final;
		void                      acceptVisitor(PstVisitor& visitor) const override;
		~ForIteration() final = default;

		[[nodiscard]]
		std::string elementType() const override {
			return "For Iteration";
		}

		[[nodiscard]] AccessLocked<IdentifierWrapper> getIteratorIdentifier() const {
			return iterator.give();
		}

		[[nodiscard]] AccessLocked<ForTypeExprHolder> getIteratorType() const {
			return type.give();
		}

		[[nodiscard]] AccessLocked<CommaExprHolder> getIterable() const { return iterable.give(); }

		/**
		 * @brief Whether the iterator is declared with `let`.
		 */
		[[nodiscard]] bool isLet() const { return is_let; }
	};

	/**
	 * @brief For declaration
	 */
	class For final: public CodeDecl {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(For, CodeDecl);
		CLONE_SUBELEMENTS();

	protected:
		NAMED_CHILD_OPT(name, IdentifierWrapper);
		NAMED_CHILD(iteration, ForIteration);
		NAMED_CHILD(body, CodeBlockOrAnyStmt);

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		explicit For(LangElementConstructionData state): CodeDecl(state) {
			element_kind = ElementKind::For;
		}

		static MBox<For> parse(LangParserState& state);
		void             dprint(std::ostream& out) const final;
		~For() final = default;

		[[nodiscard]]
		std::string elementType() const override {
			return "For";
		}

		[[nodiscard]]
		DeclKind isDeclaration() const final {
			return (name.has_value() ? DeclKind::Symbol : DeclKind::None);
		}

		[[nodiscard]]
		base::Optional<AccessLocked<IdentifierWrapper>> getDeclSymbolIdentifier() const final {
			return name.map([](const auto& acc) { return acc.give(); });
		}

		[[nodiscard]] AccessLocked<ForIteration> getIteration() const { return iteration.give(); }

		[[nodiscard]] AccessLocked<CodeBlockOrStmt> getBody() const { return body.give(); }

		/**
		 * @brief Whether the iterator is declared with `let`.
		 */
		[[nodiscard]] bool isLet() const { return iteration.internal()->isLet(); }

		void acceptVisitor(PstVisitor& visitor) const override;
	};
}
