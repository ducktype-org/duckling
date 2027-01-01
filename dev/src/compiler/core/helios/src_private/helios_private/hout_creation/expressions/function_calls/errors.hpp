// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file errors.hpp
 * @author Wojciech Rzepliński
 * @brief Errors and error messages related to function call processing.
 */
#pragma once

#include <frontend/pst_parser/elements/hierarchy/expressions/call.hpp>
#include <helios/hout/origin.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/coercions/coercion.hpp>
#include <helios/tsh/symbol_type.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/templates/template_deduction.hpp>

#include <diagnostic/message.hpp>
#include <diagnostic/source_position.hpp>

namespace compiler::helios::code {
	/**
	 * @brief These are structs representing specific reasons why a function call matching
	 * could have failed. The contents of these structs will be used to create detailed error
	 * messages.
	 */

	struct RepeatedNamedArgument final {
		usize argument_index;
	};

	struct PositionalAfterNamedArgument final {
		usize argument_index;
	};

	struct TooManyCallArguments final {
		usize valid_arguments;
		usize total_arguments;
		SymID function;
	};

	struct NamedArgumentProvidedByPositional final {
		usize argument_index;
		SymID function;
	};

	struct UnknownNamedArgument final {
		base::StrID name;
		usize       argument_index;
		SymID       function;
	};

	struct ArgumentCoercionFailure final {
		tsh::coercions::Coercion failed;
		usize                    argument_index;
		SymID                    function;
	};

	struct MissingCallArgument final {
		/** Index of the parameter of the declaration that was not filled */
		usize parameter_index;
		SymID function;
	};

	using FunctionMatchFailure = std::variant<
		TooManyCallArguments,
		NamedArgumentProvidedByPositional,
		UnknownNamedArgument,
		ArgumentCoercionFailure,
		MissingCallArgument>;

	/**
	 * @brief This variant stores errors that do not depend on the function declaration. All
	 * failures depending on the declaration should be stored in `FunctionMatchFailure`.
	 */
	using CallFailure
	    = std::variant<PositionalAfterNamedArgument, RepeatedNamedArgument, FunctionMatchFailure>;

	class OverloadCandidatesMatchError final: public dia::MessageWithCodeFragmentAndCause {
	public:
		enum class OverloadFailureKind { Ambiguous, NoneMatched };

	private:
		/**
		 * @brief No candidate matched at all
		 */
		OverloadFailureKind overload_failure_kind;

		[[nodiscard]]
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "type_check",
			         .name          = overload_failure_kind == OverloadFailureKind::NoneMatched
				                        ? "call_no_matching_candidate"
				                        : "call_ambiguous_matches" };
		}

	public:
		OverloadCandidatesMatchError(
			dia::StablePosition source_position,
			OverloadFailureKind overload_failure_kind = OverloadFailureKind::Ambiguous
		):
			  MessageWithCodeFragmentAndCause(source_position),
			  overload_failure_kind(overload_failure_kind) {}

		// void addExplore

		void addExploreCoercibleCandidates(usize no_candidates, Box<dia::MessageBase> candidate_list);

		void addExploreFailedCandidates(usize no_candidates, Box<dia::MessageBase> candidate_list);

		void addExploreExactCandidates(usize no_candidates, Box<dia::MessageBase> candidate_list);
	};

	class OverloadCandidatesMatchWarning final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]]
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "warning",
				     .family        = "misc",
				     .name          = "call_overloaded_with_pst_match"

			};
		}

	public:
		OverloadCandidatesMatchWarning(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}

		void addExploreShadowedCandidates(usize no_candidates, Box<dia::MessageBase> candidate_list);
	};

	/**
	 * @brief Creates a call error message based on the provided failure reason.
	 * @param ctx The query context.
	 * @param whole_call_origin The ElementOrigin of the entire call expression.
	 * @param arguments_origin The ElementOrigins of all arguments of the call expression.
	 * @param failure_reason The reason for the call failure.
	 * @param is_for_candidate_function Whether the message is for a candidate function
	 * (used in ambiguous matches) or for the main call error.
	 * @return A detailed error message describing the call failure.
	 */
	Box<dia::MessageBase> createDetailedCallErrorMessage(
		query::Context&            ctx,
		ElementOrigin              whole_call_origin,
		std::vector<ElementOrigin> arguments_origin,
		const CallFailure&         failure_reason,
		bool                       is_for_candidate_function
	);

	class CoercibleCandidateCoercionPointerMessage final: public dia::MessageBase {
		dia::Metadata getMetadata() const final {
			return { .template_type = "pointer_message",
			         .type          = "note",
			         .family        = "type_check",
			         .name          = "coercible_candidate_coercion_pm" };
		}

	public:
		CoercibleCandidateCoercionPointerMessage(
			std::string parameter_type, std::string argument_type
		):
			  MessageBase() {
			addArgument<dia::TextArgument>("parameter_type", std::move(parameter_type));
			addArgument<dia::TextArgument>("argument_type", std::move(argument_type));
		}
	};

	class CoercibleCandidateNote final: public dia::MessageWithCodeFragment {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "note",
			         .family        = "type_check",
			         .name          = "coercible_candidate" };
		}

	public:
		CoercibleCandidateNote(dia::StablePosition source_position):
			  MessageWithCodeFragment(source_position) {}
	};

	class ExactCandidateNote final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "note",
			         .family        = "type_check",
			         .name          = "exact_candidate" };
		}

	public:
		ExactCandidateNote(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}
	};

	class FailedCandidateNote final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "note",
			         .family        = "type_check",
			         .name          = "failed_candidate" };
		}

	public:
		FailedCandidateNote(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}
	};

	class ShadowedCandidateNote final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
				     .type          = "note",
				     .family        = "type_check",
				     .name          = "shadowed_candidate" };
		}

	public:
		ShadowedCandidateNote(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}
	};

	class NoCandidatesFoundError final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "type_check",
			         .name          = "no_candidates_found" };
		}

	public:
		NoCandidatesFoundError(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}
	};

	/**
	 * @brief Error reported when the template arguments of a called function template cannot be
	 * deduced from the arguments of the call.
	 */
	class TemplateArgumentDeductionFailedError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]] dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "type_check",
			         .name          = "template_argument_deduction_failed" };
		}

	public:
		TemplateArgumentDeductionFailedError(
			dia::StablePosition                         source_position,
			templates::TemplateDeductionFailure::Reason reason,
			std::string_view                            template_name,
			std::string_view                            parameter_name
		);
	};
}
