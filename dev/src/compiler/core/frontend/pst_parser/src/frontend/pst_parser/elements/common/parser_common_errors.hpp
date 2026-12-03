// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <diagnostic/message.hpp>

#include <string>

namespace pst::error {
	class BlockStartError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]] dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "error",
				     .family        = "parser",
				     .name          = "block_start_error" };
		}

	public:
		BlockStartError(dia::SourcePosition pos): dia::MessageWithCodeFragmentAndCause(pos) {}
	};

	class DuplicateSemicolon final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]] dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "warning",
				     .family        = "parser",
				     .name          = "duplicate_semicolon" };
		}

	public:
		DuplicateSemicolon(dia::SourcePosition pos): dia::MessageWithCodeFragmentAndCause(pos) {}
	};

	class MisplacedMutError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]] dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "error",
				     .family        = "parser",
				     .name          = "misplaced_mut" };
		}

	public:
		MisplacedMutError(dia::SourcePosition pos): dia::MessageWithCodeFragmentAndCause(pos) {}
	};

	class MutBeforeViewError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]] dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "error",
				     .family        = "parser",
				     .name          = "mut_before_view" };
		}

	public:
		MutBeforeViewError(dia::SourcePosition pos, std::string view):
			  dia::MessageWithCodeFragmentAndCause(pos) {
			addArgument<dia::TextArgument>("view", std::move(view));
		}
	};

	/**
	 * @brief Error for a `prefix` or `suffix` specifier before a `()` or `[]` operator.
	 */
	class BracketOperatorFixityError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]]
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "error",
				     .family        = "parser",
				     .name          = "bracket_operator_fixity" };
		}

	public:
		BracketOperatorFixityError(dia::SourcePosition pos):
			  dia::MessageWithCodeFragmentAndCause(pos) {}
	};

	/**
	 * @brief Error for a `prefix` or `suffix` specifier before a named operator
	 * (which can only take `infix`).
	 */
	class NamedOperatorFixityError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]]
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "error",
				     .family        = "parser",
				     .name          = "named_operator_fixity" };
		}

	public:
		// @TODO: #4275 clang-tidy false positive: `fixity` is moved, not used as a const reference.
		// NOLINTNEXTLINE(performance-unnecessary-value-param)
		NamedOperatorFixityError(dia::SourcePosition pos, std::string fixity):
			  dia::MessageWithCodeFragmentAndCause(pos) {
			addArgument<dia::TextArgument>("fixity", std::move(fixity));
		}
	};
}
