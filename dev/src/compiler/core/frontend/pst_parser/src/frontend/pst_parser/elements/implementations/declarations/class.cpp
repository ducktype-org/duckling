// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "../../hierarchy/declarations/class.hpp"

#include "../../hierarchy/expressions/ternary.hpp"
#include "../../hierarchy/not_statements/code_block.hpp"
#include "preamble.hpp"

namespace pst {
	CLONE_SUB_ELEMENTS_DEF(Class, name, base, implements, body);

	bool ExprParserHelper::untilExtendsEnd(const TokenStream& state, i64 fwd = 0) {
		return state[fwd].is(Special::Semicolon) || state[fwd].is(NamedOperator::Assign)
		    || internal::Conditions::isImplementsOrBlockGroup(state, fwd);
	}

	MBox<Class> Class::parse(LangParserState& state) {
		auto out = makeBox<Class>(state);

		if (!assertStmtChoice<Class>(state, state[0].is(Keyword::Class))) return nullptr;

		PARSE().all(Keyword::Class, &out->name);

		if (PARSE().tryEat(Keyword::Extends)) PARSE().one(&out->base);
		if (PARSE().tryEat(Keyword::Implements)) PARSE().one(&out->implements);

		// Fail fast-path to prevent panic in line below.
		if (not out->name.internal()) return nullptr;

		PST_NEW_CONTEXT({
			state.setContextClassName(out->name.internal()->unwrap());
			// Ordered, unlike the top level and namespaces: the order of the fields is the order of
			// the constructor parameters, so code that uses the class depends on it. In an ordered
			// block, the path of a statement is its index, so moving a field changes its hash.
			state.setContextBlockOrdering(BlockOrderType::Ordered);
			state.setContextStmt(StmtContext::Class);
			PARSE().one(&out->body);
		})

		PST_RETURN out;
	}

	void Class::dprint(std::ostream& out) const {
		out << R"({"name":)";
		nullAwareDprint(name, out);

		out << R"(,"Base":)";
		nullAwareDprint(base, out);

		out << R"(,"Implements":)";
		nullAwareDprint(implements, out);

		out << R"(,"body": )";
		nullAwareDprint(body, out);

		out << "}";
	}

	HashAlg& Class::addElementDataToStableHash(HashAlg& partial_hash) const { return partial_hash; }

	void Class::acceptVisitor(PstVisitor& visitor) const { visitor.visitClass(*this); }
}
