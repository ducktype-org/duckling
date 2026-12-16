// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/pst_parser/base_element/lang_parser_element.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/assignment.hpp>
#include <frontend/pst_parser/elements/hierarchy/meta.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/expr_element.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/wrapper_elements/identifier_wrapper.hpp>
#include <frontend/pst_parser/pst/parsed_pst.hpp>
#include <lsp_interface/pst_utils.hpp>

namespace duck_ls {

	bool covers(const dia::SourcePosition& position, usize offset) {
		return position.getStart() <= offset && offset <= position.getEnd();
	}

	bool overlaps(const dia::SourcePosition& position, usize first, usize last) {
		return position.getStart() < last && position.getEnd() >= first;
	}

	void forEachElementIn(
		pst::Access<pst::LangElement>                             element,
		usize                                                     first,
		usize                                                     last,
		const std::function<bool(pst::Access<pst::LangElement>)>& handler
	) {
		if (!handler(element)) return;

		for (auto child_locked: element->viewChildren()) {
			auto child = child_locked.illegalAccess();
			if (!child.has_value()) continue;
			if (!overlaps(child.value()->getSourcePosition().illegalAccess(), first, last))
				continue;

			forEachElementIn(child.value(), first, last, handler);
		}
	}

	base::Optional<pst::Access<pst::LangElement>> rootOf(
		base::Ref<compiler::frontend::SourceFile> file
	) {
		auto pst = file->getPST();
		if (pst->hasErrors()) return {};

		auto root = pst->getRootElement().illegalAccess();
		if (root.empty()) return {};
		return pst::Access<pst::LangElement>(root.value());
	}

	namespace {
		/**
		 * @brief Whether `statement` declares a symbol whose name covers `offset`.
		 */
		bool declaresNameAt(pst::Access<pst::Stmt> statement, usize offset) {
			if (statement->isDeclaration() != pst::DeclKind::Symbol) return false;

			auto identifier_locked = statement->getDeclSymbolIdentifier();
			if (!identifier_locked.has_value()) return false;

			auto identifier = identifier_locked.value().illegalAccess();
			if (!identifier.has_value()) return false;

			return covers(identifier.value()->getSourcePosition().illegalAccess(), offset);
		}

		/**
		 * @brief Looks at `element`, one of the elements on the way from the root down to
		 * `offset`, and updates `path.top_expression` and `path.declaration` depending on what
		 * it is. `getPstPath` calls this for each of them, parents before children.
		 *
		 * - A statement clears `path.top_expression`, so that inside a block expression the
		 *   expression to ask HELIOS about is the one in the statement under the cursor, not the
		 *   whole block. If the statement declares a name that covers `offset`, like the `sum`
		 *   of `var sum = …`, it becomes `path.declaration`.
		 * - An expression becomes `path.top_expression` only when `path.top_expression` is still
		 *   empty. So, over the whole path, `path.top_expression` ends up as the first expression
		 *   after the last statement, because HELIOS gives HOUT only for whole expressions.
		 *   An assignment, like `arr[0] = n`, is skipped: HELIOS treats it as a statement, not an
		 *   expression, and gives HOUT only for each of its sides.
		 */
		void recordStep(pst::Access<pst::LangElement> element, usize offset, PstPath& path) {
			if (auto statement = element.dynamicCast<pst::Stmt>()) {
				path.top_expression.reset();

				if (declaresNameAt(statement.value(), offset))
					path.declaration.emplace(statement.value());
			}

			if (path.top_expression.empty()
			    && element.dynamicCast<pst::expr::Assignment>().empty()) {
				if (auto expression = element.dynamicCast<pst::ExprElement>())
					path.top_expression.emplace(expression.value());
			}
		}
	}

	PstPath getPstPath(base::Ref<compiler::frontend::SourceFile> file, usize offset) {
		PstPath path = {};

		auto root = rootOf(file);
		if (root.empty()) return path;

		// A point is a range of one code point, so only the elements on the way down to it
		// overlap it, one on each level.
		forEachElementIn(
			root.value(), offset, offset + 1, [&](pst::Access<pst::LangElement> element) {
				recordStep(element, offset, path);
				return true;
			}
		);
		return path;
	}

}
