// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "../../hierarchy/class_elements/method.hpp"

#include "../../hierarchy/not_statements/code_block_or_expr.hpp"  // IWYU pragma: keep
#include "preamble.hpp"

namespace pst {
	CLONE_SUB_ELEMENTS_DEF(Method, name, params, ret, body);

	MBox<Method> Method::parse(LangParserState& state) {
		auto out = makeBox<Method>(state);

		if (PARSE().tryEat(Keyword::Mut)) out->is_mut = true;
		if (!assertStmtChoice<Fun>(state, state[0].is(Keyword::Fun))) return nullptr;

		PARSE().all(Keyword::Fun);
		out->operator_fixity = parseOperatorFixity(state);
		PARSE().with(&out->name, IdentifierWrapper::parseFunctionName, true);
		PARSE().one(&out->params);
		if (PARSE().tryEat(NamedOperator::SingleArrow)) PARSE().one(&out->ret);

		PST_NEW_CONTEXT({
			state.setContextBlockOrdering(BlockOrderType::Ordered);
			state.setContextStmt(StmtContext::Normal);
			PARSE().all(NamedOperator::Assign, &out->body);
		})

		// The whole body is one unlock group, a single query input.
		if (auto body = out->body.internalMut(); body != nullptr) body->startUnlockGroup();

		PST_RETURN out;
	}

	void Method::dprint(std::ostream& out) const {
		out << "{";
		if (is_mut) out << R"("is_mut":true,)";
		if (operator_fixity != OperatorFixity::None)
			out << R"("operator_fixity":")" << base::enumToStr(operator_fixity) << "\",";
		out << "\"name\":";
		nullAwareDprint(name, out);
		out << ",\"parameters\":";
		nullAwareDprint(params, out);
		out << ",\"return\":";
		if (ret)
			nullAwareDprint(ret.value(), out);
		else
			out << "\"unit\"";
		out << ",\"body\":";
		nullAwareDprint(body, out);
		out << "}";
	}

	base::Optional<AccessMaybeLocked<ExprHolder>> Method::getRet() const {
		return ret.map([](const auto& v) -> AccessMaybeLocked<ExprHolder> { return v.giveMaybeLocked(); });
	}

	HashAlg& Method::addElementDataToStableHash(HashAlg& partial_hash) const {
		addToHash(partial_hash, operator_fixity);
		addToHash(partial_hash, is_mut);
		addToHash(partial_hash, ret.has_value());
		return partial_hash;
	}

	void Method::acceptVisitor(PstVisitor& visitor) const { visitor.visitMethod(*this); }
}
