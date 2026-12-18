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
		 * @brief Element types that start groups when the element type decides.
		 */
		bool startsGroupByType(const LangElement& element) {
			if (element.isStatement()) return true;
			switch (element.getElementKind()) {
			case ElementKind::CodeBlock:
			case ElementKind::CodeBlockOrStmt:
			case ElementKind::ExprHolder:
				return true;
			default:
				return false;
			}
		}
	}

	UnlockMode decideUnlockMode(const LangElement& element, UnlockGroupScope scope) {
		if (element.getUnlockGroupStart() == UnlockGroupStart::SingleGroup) return UnlockMode::Full;
		switch (scope) {
		case UnlockGroupScope::TreeRoot:
			return UnlockMode::Full;
		case UnlockGroupScope::SingleGroup:
			return UnlockMode::Transparent;
		case UnlockGroupScope::ByElementType:
			return startsGroupByType(element) ? UnlockMode::Full : UnlockMode::Transparent;
		}
		CORE_UNREACHABLE();
	}

	UnlockGroupScope childUnlockGroupScope(const LangElement& element, UnlockGroupScope scope) {
		if (element.getUnlockGroupStart() == UnlockGroupStart::SingleGroup)
			return UnlockGroupScope::SingleGroup;
		if (scope == UnlockGroupScope::SingleGroup) return UnlockGroupScope::SingleGroup;
		return UnlockGroupScope::ByElementType;
	}
}
