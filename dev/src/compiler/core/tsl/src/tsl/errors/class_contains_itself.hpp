// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <diagnostic/message.hpp>
#include <diagnostic/stable_position.hpp>

#include <string>

namespace compiler::tsl {

	/**
	 * @brief A class which contains itself without a `box`, a `ref` or a pointer in between, e.g.
	 * `class A { a: (i32, A); }`. Such a class has no layout. Points at the name of the class and
	 * at the field through which it contains itself, and shows the whole path, e.g. `A.a._2`.
	 */
	class ClassContainsItselfError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]] dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "type_check",
			         .name          = "class_contains_itself" };
		}

	public:
		ClassContainsItselfError(
			dia::StablePosition name_position,
			dia::StablePosition field_position,
			std::string         class_name,
			std::string         path
		);
	};

}
