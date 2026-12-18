// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "unlock_grouping.hpp"

#include "lang_parser_element.hpp"

namespace pst {
	namespace {
		/**
		 * @brief Element types that are group roots when the element type decides.
		 */
		bool isGroupRootByType(const LangElement& element) {
			if (element.isStatement()) return true;
			if (!element.isElementKindSet()) return false;
			switch (element.getElementKind()) {
			case ElementKind::CodeBlock:
			case ElementKind::CodeBlockOrStmt:
			case ElementKind::ExprHolder:
				return true;
			default:
				return false;
			}
		}

		/**
		 * @brief Elements whose body is a single group: functions, methods, constructors and
		 * destructors.
		 */
		bool hasSingleGroupBody(const LangElement& element) {
			if (!element.isElementKindSet()) return false;
			switch (element.getElementKind()) {
			case ElementKind::Fun:
			case ElementKind::ClassMethod:
			case ElementKind::ClassSpecial:
				return true;
			default:
				return false;
			}
		}
	}

	UnlockMode decideUnlockMode(const LangElement& element, UnlockGroupScope scope) {
		switch (scope) {
		case UnlockGroupScope::TreeRoot:
		case UnlockGroupScope::SingleGroupStart:
			return UnlockMode::GroupRoot;
		case UnlockGroupScope::SingleGroup:
			return UnlockMode::GroupSubElement;
		case UnlockGroupScope::ByElementType:
			return isGroupRootByType(element) ? UnlockMode::GroupRoot : UnlockMode::GroupSubElement;
		}
		CORE_UNREACHABLE();
	}

	UnlockGroupScope childUnlockGroupScope(
		const LangElement& parent, UnlockGroupScope parent_scope, std::string_view child_name
	) {
		if (hasSingleGroupBody(parent) && child_name == "body")
			return UnlockGroupScope::SingleGroupStart;
		switch (parent_scope) {
		case UnlockGroupScope::SingleGroupStart:
		case UnlockGroupScope::SingleGroup:
			return UnlockGroupScope::SingleGroup;
		case UnlockGroupScope::TreeRoot:
		case UnlockGroupScope::ByElementType:
			return UnlockGroupScope::ByElementType;
		}
		CORE_UNREACHABLE();
	}
}
