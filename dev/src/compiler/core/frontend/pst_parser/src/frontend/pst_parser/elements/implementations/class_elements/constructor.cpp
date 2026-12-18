// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "../../hierarchy/class_elements/constructor.hpp"

#include "../../hierarchy/not_statements/code_block.hpp"  // IWYU pragma: keep
#include "../../hierarchy/not_statements/param.hpp"       // IWYU pragma: keep
#include "preamble.hpp"

namespace pst {
	CLONE_SUB_ELEMENTS_DEF(Constructor, ident, params, body);

	MBox<Constructor> Constructor::parse(LangParserState& state) {
		auto out = makeBox<Constructor>(state);

		CORE_ASSERT(state[0].is(state.getContext()->class_name), "Bad constructor parsing entry");

		PARSE().eatOne();

		if (!state[0].isBracketGroup(Token::Round)) {
			MBox<IdentifierWrapper> ident;
			PARSE().all(NamedOperator::Period, &ident);
			out->ident.emplace();
			PARSE().assign(&out->ident, std::move(ident));
		}

		PARSE().one(&out->params);

		PST_NEW_CONTEXT({
			state.setContextBlockOrdering(BlockOrderType::Ordered);
			state.setContextStmt(StmtContext::Normal);
			PARSE().all(NamedOperator::Assign, &out->body);
		})

		// The whole body is one unlock group, a single query input.
		if (auto body = out->body.internalMut(); body != nullptr) body->startUnlockGroup();

		PST_RETURN out;
	}

	void Constructor::dprint(std::ostream& out) const {
		out << "{";
		out << "\"name\":";
		out << "\"" << getInternalSymbolName().value().str() << "\"";
		out << ",\"params\":";
		nullAwareDprint(params, out);
		out << ",\"body\":";
		nullAwareDprint(body, out);
		out << "}";
	}

	void Constructor::acceptVisitor(PstVisitor& visitor) const { visitor.visitConstructor(*this); }
}
