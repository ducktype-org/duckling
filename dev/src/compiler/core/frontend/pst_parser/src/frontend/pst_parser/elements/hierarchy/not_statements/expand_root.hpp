// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../meta.hpp"

namespace pst {
	/**
	 * @brief Root of the PST of a macro expansion: the statements that the string of an expand
	 * statement parses to.
	 *
	 * Reads statements until the end of the expanded input, with the block order of the parsing
	 * context. It is transparent: its statements behave as if they were written in place of the
	 * expand statement.
	 */
	class ExpandRoot final: public NotStmt {
		SIMPLE_FINAL_ELEMENT_CLASS_PREAMBLE(ExpandRoot, NotStmt, type);
		CLONE_SUBELEMENTS();

	private:
		std::vector<AccessInternalAnonymous<Stmt>> statements;
		BlockOrderType                             type = BlockOrderType::Undefined;

		/**
		 * This is the division of statements inside the expansion based on their symbol
		 * declaration kind and the symbol they declare, more detailed information about symbol
		 * declaration kinds is in the declaration of Stmt.
		 */
		base::Map<base::StrID, std::vector<AccessLocked<Stmt>>> by_symbol;
		std::vector<AccessLocked<Stmt>>                         no_symbol;
		std::vector<AccessLocked<Stmt>>                         transparent;

		/**
		 * @brief Fills the by_symbol, no_symbol and transparent variables from the statements.
		 */
		void fillSymbols();

	protected:
		HashAlg& addElementDataToStableHash(HashAlg& partial_hash) const override;

	public:
		explicit ExpandRoot(LangElementConstructionData state): NotStmt(state) {
			this->element_kind = ElementKind::ExpandRoot;
		}

		/**
		 * @brief Parses statements until the end of the input.
		 */
		static MBox<ExpandRoot> parse(LangParserState& state);

		~ExpandRoot() final = default;
		void dprint(std::ostream& out) const final;

		[[nodiscard]]
		std::string elementType() const override {
			return "Expand Root";
		}

		/**
		 * @brief The expanded statements, in source order.
		 */
		[[nodiscard]]
		auto getStatements() const {
			using namespace std::views;
			static auto give_one = [](auto& acc) -> AccessLocked<Stmt> { return acc.give(); };
			return std::ranges::ref_view(statements) | transform(give_one);
		}

		[[nodiscard]]
		bool isStatementAggregate() const final {
			return true;
		}

		void calcElementPathHashRecursive() override;
	};
}
