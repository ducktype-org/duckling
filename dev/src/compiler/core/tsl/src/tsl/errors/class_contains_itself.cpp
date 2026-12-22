// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "class_contains_itself.hpp"

#include <diagnostic/core/diagnostic_arguments.hpp>

namespace compiler::tsl {

	ClassContainsItselfError::ClassContainsItselfError(
		dia::StablePosition name_position,
		dia::StablePosition field_position,
		std::string         class_name,
		std::string         path
	):
		  MessageWithCodeFragmentAndCause(name_position) {
		addArgument<dia::TextArgument>("class_name", std::move(class_name));
		addArgument<dia::TextArgument>("path", std::move(path));
		addPointerMessage({ "field", field_position });
	}

}
