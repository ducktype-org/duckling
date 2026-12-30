// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "../../hierarchy/not_statements/expand_root.hpp"

#include "preamble.hpp"

namespace pst {
	void ExpandRoot::cloneSubElements(const ExpandRoot& other) {
		ELEMENT_CLONE_SUB_ELEMENT(statements);
		ParentClass::cloneSubElements(other);
	}

	MBox<ExpandRoot> ExpandRoot::parse(LangParserState& state) {
		auto order_type = state.getContext()->block_order;

		CORE_ASSERT(
			order_type != BlockOrderType::Undefined, "Parsing with an undefined ordering type"
		);

		auto out = makeBox<ExpandRoot>(state);

		out->type = order_type;

		PST_WHILE(state.notEmpty()) {
			MBox<Stmt> stmt;
			PARSE().one(&stmt);
			if (stmt) {
				out->statements.emplace_back(nullptr);
				PARSE().assign(&out->statements.back(), std::move(stmt));
			}
			PST_WHILE(state.ctokens().peek().is(Special::Semicolon)) {
				state.logInt(makeBox<error::DuplicateSemicolon>(state.getPosition()));
				state.tokens().skip();
			}
		}

		return out;
	}

	void ExpandRoot::calcElementPathHashRecursive() {
		auto path = getElementPathHash();
		if (type == BlockOrderType::Ordered) {
			auto ordered = hashing::ComponentHash(path, "ordered");
			calcIndexedListChildPath<Stmt>({ statements }, ordered);
		} else if (type == BlockOrderType::Unordered) {
			auto unordered = hashing::ComponentHash(path, "unordered");
			calcOrderedListChildPath(statements, unordered);
		}
	}

	void ExpandRoot::dprint(std::ostream& out) const {
		out << "[";
		for (auto& stmt: statements) {
			nullAwareDprint(stmt, out);
			out << ", ";
		}
		out << "]";
	}

	HashAlg& ExpandRoot::addElementDataToStableHash(HashAlg& partial_hash) const {
		addToHash(partial_hash, statements.size());
		addToHash(partial_hash, type);
		return partial_hash;
	}
}
