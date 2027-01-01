// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/pst_parser/elements/hierarchy/declarations/function.hpp>
#include <frontend/pst_parser/elements/hierarchy/expr_holders.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/all_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <helios/hout/elements/stmt.hpp>
#include <helios/hout/hout.hpp>
#include <helios/hout/origin.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/coercions/coercion.hpp>
#include <helios/tsh/coercions/coercion_rank.hpp>
#include <helios/tsh/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/expressions/coercions/coercions.hpp>
#include <helios_private/hout_creation/expressions/function_calls/call_processing.hpp>
#include <helios_private/hout_creation/expressions/function_calls/errors.hpp>
#include <helios_private/hout_creation/expressions/hout_of_subexpr.hpp>
#include <helios_private/hout_creation/expressions/operators.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/lookup/errors.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/lookup/lookup_result.hpp>
#include <helios_private/pst_layer/unlock_or_fail.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/templates/template_deduction.hpp>
#include <helios_private/templates/templates.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/pointers/box.hpp>
#include <base/types/ints.hpp>

#include <diagnostic/message.hpp>
#include <diagnostic/placeholder.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/query_result.hpp>

#include <algorithm>
#include <compare>
#include <utility>
#include <vector>

namespace compiler::helios::code {

	// =================== Argument Origin Variants ===================

	/**
	 * After the matching against a function overload we keep the information about from where each
	 * argument value should come from. E.x. `foo(a: int, b: bool, c: string = "hello")` and
	 * call `foo(10, b=true)` will have the following origins:
	 * - argument 0: PositionalArgumentOrigin(0) - index in the list of positional arguments
	 * - argument 1: NamedArgumentOrigin(0) - index in the list of named arguments
	 * - argument 2: DefaultArgumentOrigin(ref to expression `"hello"`)
	 */

	struct PositionalArgumentOrigin final {
		// We can't keep a direct reference to the argument because we would like to move
		// from the positional arguments vector later, so we just keep the index.
		usize index_in_positional_args;
	};

	struct NamedArgumentOrigin final {
		// Same as above.
		usize index_in_named_args;
	};

	struct DefaultArgumentOrigin final {
		// This is a shortcut to avoid keeping the entire function declaration around.
		CRef<Expr> default_value_expr;
	};

	using ArgumentOrigin
	    = std::variant<DefaultArgumentOrigin, NamedArgumentOrigin, PositionalArgumentOrigin>;

	// =================== Match Result Variants ===================

	using tsh::coercions::Coercion;
	using tsh::coercions::CoercionMode;
	using tsh::coercions::CoercionRank;

	using ArgumentCoercions = std::vector<base::Optional<Coercion>>;

	struct Match final {
		/**
		 * The function that was matched.
		 */
		SymID function;

		/**
		 * The origin of each argument in the call.
		 */
		std::vector<ArgumentOrigin> argument_origin;

		/**
		 * The coercion of each argument into its parameter.
		 */
		ArgumentCoercions coercions;

		/**
		 * How well each argument matched its parameter, in the order the arguments were written.
		 */
		std::vector<CoercionRank> argument_ranks;

		/**
		 * @brief Whether this is an exact match.
		 */
		[[nodiscard]]
		bool isExact() const {
			return std::ranges::all_of(argument_ranks, [](const CoercionRank rank) {
				return rank.isIdentity();
			});
		}

		/**
		 * @brief Compares the two candidates. The "smaller" one is the better match.
		 *
		 * Candidates are compared argument by argument. A candidate is better only when it's at
		 * least as good everywhere, and better on at least one argument. Two candidates that are
		 * each better at different arguments are unordered.
		 */
		[[nodiscard]]
		std::partial_ordering operator<=>(const Match& other) const {
			CORE_ASSERT(
				argument_ranks.size() == other.argument_ranks.size(), "Argument count should match"
			);

			bool better_somewhere = false;
			bool worse_somewhere  = false;
			for (const auto& [mine, theirs]: std::views::zip(argument_ranks, other.argument_ranks)) {
				better_somewhere = better_somewhere || mine.dominates(theirs);
				worse_somewhere  = worse_somewhere || theirs.dominates(mine);
			}

			if (better_somewhere && worse_somewhere) return std::partial_ordering::unordered;
			if (better_somewhere) return std::partial_ordering::less;
			if (worse_somewhere) return std::partial_ordering::greater;
			return std::partial_ordering::equivalent;
		}
	};

	struct NoMatch final {
		SymID                function;
		FunctionMatchFailure reason;
	};

	using MatchResult = std::variant<Match, NoMatch>;

	namespace {

		/**
		 * @brief The mode of coercion to use for overload resolution.
		 *
		 * This is different from CoercionMode because it determines the behaviour to be used for
		 * all arguments, not just a single one. This is useful, for example, for certain
		 * operators, such as comparison operators, where all arguments may be implicitly
		 * taken by reference.
		 *
		 * This may disappear in the future, once passing arguments by reference is refined.
		 */
		enum class OverloadCoercionMode {
			/// Only the regular implicit coercions.
			Default,
			/// Self may be implicitly taken by `ref`.
			ImplicitRefOfSelf,
			/// All arguments may be implicitly taken by `ref`.
			ImplicitRefOfAll
		};

		CoercionMode coercionModeForArg(
			const OverloadCoercionMode overload_mode, const usize arg_index
		) {
			switch (overload_mode) {
			case OverloadCoercionMode::Default:
				return CoercionMode::Default;
			case OverloadCoercionMode::ImplicitRefOfSelf:
				return arg_index == 0 ? CoercionMode::ImplicitRefOf : CoercionMode::Default;
			case OverloadCoercionMode::ImplicitRefOfAll:
				return CoercionMode::ImplicitRefOf;
			default:
				CORE_UNREACHABLE();
			}
		}

		/**
		 * Checks if a function can be called with the given arguments for overload resolution
		 * based on function declaration.
		 *
		 * @param coercion_mode The coercion mode of the positional arguments, which allows the
		 * `self` argument or all arguments of a method to be implicitly taken by `ref`.
		 */
		MatchResult matchOverloadCandidate(
			query::Context&                                        ctx,
			SymID                                                  fun,
			const std::vector<Box<Expr>>&                          positional_arguments,
			const std::vector<std::tuple<base::StrID, Box<Expr>>>& named_arguments,
			const OverloadCoercionMode                             coercion_mode
		) {
			auto& decl = ctx.query<QueryDeclOfFun>(fun)->valueOrThrow();
			std::vector<base::Optional<ArgumentOrigin>> argument_origin(decl.parameters.size());
			ArgumentCoercions                           coercions(decl.parameters.size());
			std::vector<CoercionRank>                   argument_ranks(
				positional_arguments.size() + named_arguments.size(), CoercionRank::identity()
			);

			if (positional_arguments.size() > decl.parameters.size())
				return NoMatch{ .function = fun,
				                .reason   = TooManyCallArguments{
									.valid_arguments = decl.parameters.size(),
									.total_arguments = positional_arguments.size(),
									.function        = fun } };

			// Go over positional arguments.
			for (usize i{ 0 }; i < positional_arguments.size(); i++) {
				const tsh::ValueType expected_type = decl.parameters[i].type;
				Coercion             coercion      = coercions::coercionOf(
					ctx,
					positional_arguments[i].ref(),
					expected_type,
					coercions::HandOverKind::Regular,
					coercionModeForArg(coercion_mode, i)
				);

				if (coercion.isRefused()) {
					return NoMatch{ .function = fun,
					                .reason   = ArgumentCoercionFailure{
										.failed         = coercion,
										.argument_index = i,
										.function       = fun,
									} };
				}

				argument_ranks[i] = coercion.getRank();

				// Position in the parameter list is the same as in the positional arguments list.
				argument_origin[i].emplace(
					PositionalArgumentOrigin{ .index_in_positional_args = i }
				);
				coercions[i].emplace(std::move(coercion));
			}


			// Go over named arguments.
			for (usize i{ 0 }; i < named_arguments.size(); i++) {
				base::Optional<usize> param_idx_with_matching_name{};
				auto&                 name = std::get<0>(named_arguments[i]);
				for (usize param_idx{ 0 }; param_idx < decl.parameters.size(); param_idx++) {
					if (decl.parameters[param_idx].name == name) {
						if (argument_origin[param_idx].has_value())
							return NoMatch{ .function = fun,
							                .reason   = NamedArgumentProvidedByPositional{
												.argument_index = positional_arguments.size() + i,
												.function       = fun } };

						param_idx_with_matching_name = param_idx;
						break;
					}
				}

				// Name mismatch case.
				if (param_idx_with_matching_name.empty())
					return NoMatch{ .function = fun,
					                .reason   = UnknownNamedArgument{
										.name           = name,
										.argument_index = positional_arguments.size() + i,
										.function       = fun } };

				const usize          param_idx     = param_idx_with_matching_name.value();
				const tsh::ValueType expected_type = decl.parameters[param_idx].type;
				Coercion             coercion      = coercions::coercionOf(
					ctx, std::get<1>(named_arguments[i]).ref(), expected_type
				);

				if (coercion.isRefused()) {
					return NoMatch{ .function = fun,
					                .reason   = ArgumentCoercionFailure{
										.failed         = coercion,
										.argument_index = positional_arguments.size() + i,
										.function       = fun,
									} };
				}

				argument_ranks[positional_arguments.size() + i] = coercion.getRank();

				argument_origin[param_idx] = NamedArgumentOrigin{ .index_in_named_args = i };
				coercions[param_idx].emplace(std::move(coercion));
			}

			// Go over default arguments.
			for (usize i{ 0 }; i < decl.parameters.size(); i++) {
				if (not argument_origin[i].has_value()) {
					if (decl.parameters[i].initial_value.has_value())
						argument_origin[i].emplace(
							DefaultArgumentOrigin{ decl.parameters[i].initial_value.value().ref() }
						);
					else
						return NoMatch{ .function = fun,
						                .reason   = MissingCallArgument{ .parameter_index = i,
							                                             .function        = fun } };
				}
			}

			std::vector<ArgumentOrigin> argument_origin_final
			    = argument_origin
			    | std::views::transform([](const base::Optional<ArgumentOrigin>& opt) {
					  return opt.value();
				  })
			    | std::ranges::to<std::vector>();

			return Match{ .function        = fun,
			              .argument_origin = std::move(argument_origin_final),
			              .coercions       = std::move(coercions),
			              .argument_ranks  = std::move(argument_ranks) };
		}

		/**
		 * @brief Given function symbol and Box<Expr> of all the arguments and argument origins
		 * constructs a helios Expr representing the call of the function. Construction of the
		 * expressions will move the arguments.
		 * @p argument_origin defines the actual structure of the arguments, while @p
		 * positional_arguments and @p named_arguments define their content.
		 *
		 * @param ctx Query context
		 * @param fun The function symbol being called
		 * @param pst_origin The origins of the expression.
		 * @param call_arguments The arguments of the call. Will be moved.
		 * @param argument_origin The origin of each argument in the call (e.x. first argument is
		 * positional, second is named, third is default, etc.)
		 * @param coercions The coercion to apply to each argument, if there is one
		 *
		 * @return Box<CallExpr> representing the function call
		 */
		Box<Expr> constructCallExpr(
			query::Context&                    ctx,
			SymID                              fun,
			const CallPstOrigin&               pst_origin,
			CallArguments                      call_arguments,
			const std::vector<ArgumentOrigin>& argument_origin,
			const ArgumentCoercions&           coercions
		) {
			std::vector<Box<Expr>> final_arguments;
			final_arguments.reserve(argument_origin.size());

			for (usize i{ 0 }; i < argument_origin.size(); i++) {
				Box<Expr> expr = [&] {
					variant_match(argument_origin[i]) {
						variant_case(PositionalArgumentOrigin, positional_origin) {
							return std::move(
								call_arguments
									.positional_arguments[positional_origin.index_in_positional_args]
							);
						}
						variant_case(NamedArgumentOrigin, named_argument) {
							return std::move(
								std::get<1>(call_arguments
								                .named_arguments[named_argument.index_in_named_args])
							);
						}
						variant_case(DefaultArgumentOrigin, default_argument) {
							return default_argument.default_value_expr->clone();
						}
					}
					CORE_UNREACHABLE();
				}();

				if_opt_some(coercions[i], coercion) {
					expr = coercions::applyCoercion(ctx, coercion, std::move(expr));
				}
				final_arguments.push_back(std::move(expr));
			}
			return makeBox<CallExpr>(
				ctx,
				pst_origin.whole_call_origin,
				makeBox<IdentifierExpr>(ctx, pst_origin.callee_origin, fun),
				std::move(final_arguments)
			);
		}

		/**
		 * @brief Given function symbol (assumed to be a builtin operator) and Box<Expr> of all the
		 * arguments and argument origins, constructs a helios Expr representing the evaluation of
		 * the operator. This will end up being a Builtin(Bi/U)naryExpr, or defer to a CallExpr.
		 * Construction of the expressions will move the arguments.
		 * @p argument_origin defines the actual structure of the arguments, while @p
		 * positional_arguments and @p named_arguments define their content.
		 *
		 * @note May construct a BinaryOperatorExpr or a CallExpr depending on what the HELIoS
		 * operator translates to in the lower level.
		 */
		Box<Expr> constructHOUTBuiltinOpExpr(
			query::Context&          ctx,
			const CallPstOrigin&     pst_origin,
			const SymID              fun,
			CallArguments            call_arguments,
			const ArgumentCoercions& coercions
		) {
			const auto call_origin = pst_origin.whole_call_origin;
			auto       hout_op
			    = ctx.query<QueryRegularBuiltinOperatorSymbols>({})->atMaybe(fun).value()->op;
			auto& arguments = call_arguments.positional_arguments;

			std::vector<Box<Expr>> coerced_args;
			coerced_args.reserve(arguments.size());
			for (usize i{ 0 }; i < arguments.size(); i++) {
				Box<Expr> argument = std::move(arguments.at(i));
				if_opt_some(coercions.at(i), coercion) {
					argument = coercions::applyCoercion(ctx, coercion, std::move(argument));
				}
				coerced_args.emplace_back(std::move(argument));
			}

			variant_match(hout_op) {
				variant_case(BuiltinUnary, unary_op) {
					return makeBox<UnaryOperatorExpr>(
						ctx, call_origin, unary_op, std::move(coerced_args.at(0))
					);
				}
				variant_case(BuiltinBinary, op) {
					return makeBox<BinaryOperatorExpr>(
						ctx,
						call_origin,
						op,
						std::move(coerced_args.at(0)),
						std::move(coerced_args.at(1))
					);
				}
				variant_case(RegularBuiltinOperator::FunctionCall, call) {
					return makeBox<CallExpr>(
						ctx,
						call_origin,
						makeBox<IdentifierExpr>(ctx, pst_origin.callee_origin, call.function_symbol),
						std::move(coerced_args)
					);
				}
			}
			CORE_UNREACHABLE();
		}

		void appendExactMatchesErrors(
			query::Context&                    ctx,
			Box<OverloadCandidatesMatchError>& main_msg,
			const std::vector<Match>&          exact_matches,
			bool                               as_a_link = false
		) {
			if (exact_matches.empty()) return;
			// We have to differentiate between first candidate because all the other candidates
			// will be attached to it.
			base::Optional<Box<dia::MessageBase>> first_candidate_msg{};
			for (const auto& match: exact_matches) {
				auto candidate_note = [&] -> Box<dia::MessageBase> {
					auto& decl = ctx.query<QueryDeclOfFun>(match.function)->valueOrThrow();

					// @TODO: #2110 unify diagnostics between user-defined and generated functions.
					if_opt_none(decl.origin.getStablePosition()) {
						const auto type = ctx.query<QueryTypeOfSymbol>(match.function)
						                      ->valueOrThrow()
						                      .getValueType();
						return makeBox<dia::PlaceholderError>(
							"Found exact candidate.",
							base::strConcat(
								"Candidate is compiler-generated, with type "
						        + type.sourceTypeName(ctx) + "."
							)
						);
					}
					return makeBox<ExactCandidateNote>(decl.origin.getStablePosition().value());
				}();

				if (not first_candidate_msg.has_value())
					first_candidate_msg.emplace(std::move(candidate_note));
				else
					first_candidate_msg.value()->addAttachedMessage(std::move(candidate_note));
			}

			if (as_a_link)
				main_msg->addExploreExactCandidates(
					exact_matches.size(), std::move(first_candidate_msg).value()
				);
			else
				main_msg->addAttachedMessage(std::move(first_candidate_msg).value());
		}

		void appendCoercibleMatchesErrors(
			query::Context&                    ctx,
			Box<OverloadCandidatesMatchError>& main_msg,
			const std::vector<Match>&          coercible_matches,
			bool                               as_a_link
		) {
			if (coercible_matches.empty()) return;
			// We have to differentiate between first candidate because all the other candidates
			// will be attached to it.
			base::Optional<Box<dia::MessageBase>> first_candidate_msg{};
			for (const auto& match: coercible_matches) {
				auto candidate_note = [&] -> Box<dia::MessageBase> {
					auto& decl = ctx.query<QueryDeclOfFun>(match.function)->valueOrThrow();

					// @TODO: #2110 unify diagnostics between user-defined and generated functions.
					if_opt_none(decl.origin.getStablePosition()) {
						const auto type = ctx.query<QueryTypeOfSymbol>(match.function)
						                      ->valueOrThrow()
						                      .getValueType();
						return makeBox<dia::PlaceholderNote>(
							"Found coercible candidate.",
							"Candidate is compiler-generated, with type " + type.sourceTypeName(ctx)
						        + "."
						);
					}

					auto decl_pos = decl.origin.getStablePosition().value();

					auto result = makeBox<CoercibleCandidateNote>(decl_pos);
					for (usize i{ 0 }; i < match.coercions.size(); i++) {
						if_opt_none(match.coercions[i]) continue;
						const Coercion& coercion = match.coercions[i].value();
						if (not coercion.getRank().isIdentity()) {
							if_opt_none(decl.parameters[i].origin.getStablePosition()) continue;
							auto param_pos = decl.parameters[i].origin.getStablePosition().value();

							auto pm = makeBox<CoercibleCandidateCoercionPointerMessage>(
								coercion.getTarget().sourceTypeName(ctx),
								coercion.getSource().getValueType().sourceTypeName(ctx)
							);
							auto pm_message_id = dia::MessageBase::getUniqueID();
							result->addLinkedMessage(pm_message_id, std::move(pm));

							result->addPointerMessage("coercion", param_pos, pm_message_id);
						}
					}
					return result;
				}();

				if (not first_candidate_msg.has_value())
					first_candidate_msg.emplace(std::move(candidate_note));
				else
					first_candidate_msg.value()->addAttachedMessage(std::move(candidate_note));
			}

			if (as_a_link)
				main_msg->addExploreCoercibleCandidates(
					coercible_matches.size(), std::move(first_candidate_msg).value()
				);
			else
				main_msg->addAttachedMessage(std::move(first_candidate_msg).value());
		}

		void appendFailedMatchesErrors(
			query::Context&                    ctx,
			Box<OverloadCandidatesMatchError>& main_msg,
			const CallPstOrigin&               call_pst_origin,
			const std::vector<NoMatch>&        failed_matches,
			bool                               as_a_link
		) {
			if (failed_matches.empty()) return;
			// We have to differentiate between first candidate because all the other candidates
			// will be attached to it.
			base::Optional<Box<dia::MessageBase>> first_candidate_msg{};
			for (const auto& [function, reason]: failed_matches) {
				auto candidate_note = [&] -> Box<dia::MessageBase> {
					auto& decl = ctx.query<QueryDeclOfFun>(function)->valueOrThrow();

					// @TODO: #2110 unify diagnostics between user-defined and generated functions.
					if_opt_none(decl.origin.getStablePosition()) {
						const auto type
						    = ctx.query<QueryTypeOfSymbol>(function)->valueOrThrow().getValueType();
						return makeBox<dia::PlaceholderNote>(
							"Candidate failed to match.",
							"Candidate is compiler-generated, with type " + type.sourceTypeName(ctx)
						        + "."
						);
					}

					return makeBox<FailedCandidateNote>(decl.origin.getStablePosition().value());
				}();

				candidate_note->addAttachedMessage(createDetailedCallErrorMessage(
					ctx,
					call_pst_origin.whole_call_origin,
					call_pst_origin.arguments_origin,
					reason,
					true
				));

				if (first_candidate_msg.empty())
					first_candidate_msg.emplace(std::move(candidate_note));
				else
					first_candidate_msg.value()->addAttachedMessage(std::move(candidate_note));
			}

			if (as_a_link)
				main_msg->addExploreFailedCandidates(
					failed_matches.size(), std::move(first_candidate_msg).value()
				);
			else
				main_msg->addAttachedMessage(std::move(first_candidate_msg).value());
		}

		void appendShadowedMatchesWarnings(
			query::Context&                      ctx,
			Box<OverloadCandidatesMatchWarning>& main_msg,
			const std::vector<Match>&            shadowed_matches
		) {
			if (shadowed_matches.empty()) return;
			// We have to differentiate between first candidate because all the other candidates
			// will be attached to it.
			base::Optional<Box<dia::MessageBase>> first_candidate_msg{};
			for (const auto& match: shadowed_matches) {
				auto candidate_note = [&] -> Box<dia::MessageBase> {
					auto& decl = ctx.query<QueryDeclOfFun>(match.function)->valueOrThrow();

					// @TODO: #2110 unify diagnostics between user-defined and generated functions.
					if_opt_none(decl.origin.getStablePosition()) {
						const auto type = ctx.query<QueryTypeOfSymbol>(match.function)
						                      ->valueOrThrow()
						                      .getValueType();
						return makeBox<dia::PlaceholderWarning>(
							"Shadowed equally good candidate.",
							base::strConcat(
								"Candidate is compiler-generated, with type "
								+ type.sourceTypeName(ctx) + "."
							)
						);
					}
					return makeBox<ShadowedCandidateNote>(decl.origin.getStablePosition().value());
				}();

				if (not first_candidate_msg.has_value())
					first_candidate_msg.emplace(std::move(candidate_note));
				else
					first_candidate_msg.value()->addAttachedMessage(std::move(candidate_note));
			}

			main_msg->addAttachedMessage(std::move(first_candidate_msg).value());
		}

		using OverloadResolutionResult
		    = std::tuple<SymID, std::vector<ArgumentOrigin>, ArgumentCoercions>;

		/**
		 * @brief Performs overload resolution for a function call, taking into account coercions,
		 * positional and named arguments. Performs diagnostic logging in case of resolution
		 * failure. Returns the symbol of the function that should be called, the ArgumentOrigins
		 * for the arguments and the coercions which should be applied to them (if any).
		 *
		 * @note Does *NOT* take into account the name of each candidate. Resolution is performed
		 * solely based on how well the arguments match the parameters from the declaration.
		 *
		 * @param method_candidates The candidates which are methods, so their first positional
		 * argument is `self` and may be implicitly taken by `ref`.
		 * @param method_coercion_mode The coercion mode to be applied to method candidates.
		 * Besides `self`, this includes the right-hand side of a binary operator method.
		 * @param prefer_pst Whether to choose candidate from pst when match is otherwise ambigous
		 * @return The function symbol, the argument origins, and the coercions.
		 */
		query::QResult<OverloadResolutionResult> doOverloadResolution(
			query::Context&            ctx,
			const std::vector<SymID>&  candidates,
			const CallArguments&       call_arguments,
			const CallPstOrigin&       pst_origin,
			const std::vector<SymID>&  method_candidates = {},
			const OverloadCoercionMode method_coercion_mode
			= OverloadCoercionMode::ImplicitRefOfSelf,
			const bool prefer_pst = false
		) {
			if (candidates.empty()) {
				ctx.log<NoCandidatesFoundError>(
					pst_origin.whole_call_origin.getStablePosition().value()
				);
				return query::Failed();
			}

			std::vector<Match>   matches;
			std::vector<NoMatch> no_match;

			for (const auto candidate: candidates) {
				MatchResult match = matchOverloadCandidate(
					ctx,
					candidate,
					call_arguments.positional_arguments,
					call_arguments.named_arguments,
					std::ranges::contains(method_candidates, candidate)
						? method_coercion_mode
						: OverloadCoercionMode::Default
				);

				variant_match(match) {
					variant_case(Match, data) { matches.push_back(std::move(data)); }
					variant_case(NoMatch, data) {
						no_match.push_back(data);
						// For now ignore it, it is handled by the logic below.
					}
				}
			}

			if (not matches.empty()) {
				const auto is_best = [&](const Match& match) {
					return std::ranges::none_of(matches, [&](const Match& other) {
						return other < match;
					});
				};

				std::vector<usize> best;
				for (usize i = 0; i < matches.size(); i++)
					if (is_best(matches.at(i))) best.push_back(i);

				// Exactly one best candidate. Success.
				if (best.size() == 1) {
					Match& winner = matches.at(best.front());
					return OverloadResolutionResult{
						winner.function,
						std::move(winner.argument_origin),
						std::move(winner.coercions),
					};
				}

				if (prefer_pst) {
					const auto is_pst = [&](const Match& match) {
						auto& decl = ctx.query<QueryDeclOfFun>(match.function)->valueOrThrow();
						return decl.origin.getStablePosition().has_value();
					};

					std::vector<usize> best_pst;
					for (const auto& i: best)
						if (is_pst(matches.at(i))) best_pst.push_back(i);

					// Exactly one best candidate declared in the PST. Success.
					if (best_pst.size() == 1) {
						Match& winner = matches.at(best_pst.front());

						// @TODO: Log a note about discarded matches / shadowed candidates
						auto main_msg = makeBox<OverloadCandidatesMatchWarning>(
							pst_origin.whole_call_origin.getStablePosition().value()
						);

						std::vector<Match> shadowed;
						for (const auto& i: best)
							if (not std::ranges::contains(best_pst, i))
								shadowed.push_back(std::move(matches.at(i)));
						appendShadowedMatchesWarnings(ctx, main_msg, shadowed);

						ctx.log(std::move(main_msg));

						return OverloadResolutionResult{
							winner.function,
							std::move(winner.argument_origin),
							std::move(winner.coercions),
						};
					}
				}


				// Otherwise the call is ambiguous
				std::vector<Match> exact;
				std::vector<Match> coercible;
				std::vector<Match> beaten;
				for (usize i = 0; i < matches.size(); i++)
					if (not std::ranges::contains(best, i))
						beaten.push_back(std::move(matches.at(i)));
					else if (matches.at(i).isExact())
						exact.push_back(std::move(matches.at(i)));
					else
						coercible.push_back(std::move(matches.at(i)));

				auto main_msg = makeBox<OverloadCandidatesMatchError>(
					pst_origin.whole_call_origin.getStablePosition().value()
				);

				if (not exact.empty()) {
					appendExactMatchesErrors(ctx, main_msg, exact, false);
					for (Match& match: beaten) coercible.push_back(std::move(match));
					appendCoercibleMatchesErrors(ctx, main_msg, coercible, true);
				} else {
					appendCoercibleMatchesErrors(ctx, main_msg, coercible, false);
				}

				appendFailedMatchesErrors(ctx, main_msg, pst_origin, no_match, true);
				ctx.log(std::move(main_msg));
				return query::Failed();
			}

			if (candidates.size() == 1) {
				ctx.log(createDetailedCallErrorMessage(
					ctx,
					pst_origin.whole_call_origin,
					pst_origin.arguments_origin,
					no_match[0].reason,
					false
				));
			} else {
				auto main_msg = makeBox<OverloadCandidatesMatchError>(
					pst_origin.whole_call_origin.getStablePosition().value(),
					OverloadCandidatesMatchError::OverloadFailureKind::NoneMatched
				);
				appendFailedMatchesErrors(ctx, main_msg, pst_origin, no_match, false);
				ctx.log(std::move(main_msg));
			}

			return query::Failed();
		}

		/**
		 * @brief Unlocks (each one once) all arguments of the given call expression.
		 */
		std::vector<pst::Access<pst::CallArgument>> unlockCallArgs(
			query::Context& ctx, pst::Access<pst::expr::Call> call_expr
		) {
			std::vector<pst::Access<pst::CallArgument>> args;
			for (auto&& arg: *call_expr->getArgs().unlock(ctx)) args.push_back(arg.unlock(ctx));
			return args;
		}

		/**
		 * @brief Unwraps and validates call arguments from PST, populating positional and named
		 * argument collections.
		 * @param ctx Query context
		 * @param call_expr The PST call expression containing arguments
		 * @param[out] positional_arguments Output vector for positional arguments
		 * @param[out] named_arguments Output map for named arguments
		 * @return A vector of argument origins if successful, or a failure result if validation
		 * fails.
		 */
		query::QResult<std::vector<ElementOrigin>> fillCallArgs(
			query::Context&                                  ctx,
			pst::Access<pst::expr::Call>                     call_expr,
			ElementOrigin                                    whole_call_origin,
			std::vector<Box<Expr>>&                          positional_arguments,
			std::vector<std::tuple<base::StrID, Box<Expr>>>& named_arguments
		) {
			usize                      arg_index = 0;
			std::vector<ElementOrigin> arguments_origin;

			const auto args = unlockCallArgs(ctx, call_expr);
			arguments_origin.reserve(args.size());
			for (const auto& arg: args) arguments_origin.emplace_back(pstOrigin(arg));

			for (const auto& arg: args) {
				auto arg_expr_result
				    = subExprFromPST(ctx, unlockOrFail(ctx, arg->getArg().unlock(ctx)->getExpr()));
				UNPACK_QRESULT_MOVE(auto arg_expr =, arg_expr_result);

				if (arg->isNamedArg()) {
					base::StrID arg_name = arg->getArgName().value().unlock(ctx)->unwrap();
					for (auto&& [existing_name, _]: named_arguments) {
						if (existing_name == arg_name) {
							auto error = RepeatedNamedArgument{ arg_index };
							ctx.log(createDetailedCallErrorMessage(
								ctx, whole_call_origin, arguments_origin, error, false
							));
							return query::Failed();
						}
					}
					named_arguments.emplace_back(arg_name, std::move(arg_expr));
				} else {
					if (!named_arguments.empty()) {
						auto error = PositionalAfterNamedArgument{ arg_index };
						ctx.log(createDetailedCallErrorMessage(
							ctx, whole_call_origin, arguments_origin, error, false
						));
						return query::Failed();
					}

					positional_arguments.emplace_back(std::move(arg_expr));
				}
				arg_index++;
			}
			return arguments_origin;
		}

		/**
		 * @brief Logs why the template arguments of @p template_sym_id could not be deduced for
		 * the call.
		 */
		void logTemplateDeductionFailure(
			query::Context&                            ctx,
			SymID                                      template_sym_id,
			const templates::TemplateDeductionFailure& failure,
			const ElementOrigin&                       whole_call_origin
		) {
			ctx.log<TemplateArgumentDeductionFailedError>(
				whole_call_origin.getStablePosition().value(),
				failure.reason,
				name(template_sym_id).strView(),
				failure.parameter_name.strView()
			);
		}

		/**
		 * @brief Replaces each function template among @p candidates by the template baked with
		 * the arguments deduced from @p call_arguments.
		 *
		 * A template whose arguments cannot be deduced is not a candidate. The reason is reported
		 * only if no candidate is left. A function found both directly and as a baked template,
		 * like a template function calling itself, is a single candidate.
		 */
		query::QResult<std::vector<SymID>> resolveFunctionTemplates(
			query::Context&           ctx,
			const std::vector<SymID>& candidates,
			const CallArguments&      call_arguments,
			const ElementOrigin&      whole_call_origin
		) {
			std::vector<SymID>                                                    resolved;
			base::Optional<std::pair<SymID, templates::TemplateDeductionFailure>> failure;

			for (const auto candidate: candidates) {
				if (kind(candidate) != SymbolKind::Template) {
					if (not std::ranges::contains(resolved, candidate))
						resolved.push_back(candidate);
					continue;
				}

				templates::TemplateDeductionKey key{
					.template_sym_id           = candidate,
					.positional_argument_types = {},
					.named_argument_types      = {},
				};
				for (const auto& arg: call_arguments.positional_arguments)
					key.positional_argument_types.push_back(arg->expression_type.getValueType());
				for (const auto& [arg_name, arg]: call_arguments.named_arguments)
					key.named_argument_types.emplace_back(
						arg_name, arg->expression_type.getValueType()
					);

				UNPACK_QRESULT_CREF(
					const auto& deduction =,
					ctx.query<templates::QueryTemplateArgumentDeduction>(key)
				);

				variant_match(deduction) {
					variant_case(std::vector<ctv::CompileTimeValue>, arguments) {
						UNPACK_QRESULT(
							const auto baked =,
							ctx.query<templates::QueryBakeTemplateSymID>({
								.template_sym_id    = candidate,
								.template_arguments = arguments,
							})
						);
						if (not std::ranges::contains(resolved, baked)) resolved.push_back(baked);
					}
					variant_case(templates::TemplateDeductionFailure, data) {
						if (not failure.has_value()) failure = std::pair{ candidate, data };
					}
				}
			}

			if (resolved.empty() and failure.has_value()) {
				logTemplateDeductionFailure(
					ctx, failure.value().first, failure.value().second, whole_call_origin
				);
				return query::Failed();
			}

			return resolved;
		}
	}

	query::QResult<Box<Expr>> processFunctionCall(
		query::Context&               ctx,
		const std::vector<SymID>&     candidates,
		pst::Access<pst::LangElement> callee_element,
		pst::Access<pst::expr::Call>  call_expr
	) {
		auto whole_call_origin = multiplePstOriginOrdered({ callee_element, call_expr });

		// Unwrap and validate call arguments.
		std::vector<Box<Expr>>                          positional_arguments;
		std::vector<std::tuple<base::StrID, Box<Expr>>> named_arguments;
		UNPACK_QRESULT(
			auto arguments_origin =,
			fillCallArgs(ctx, call_expr, whole_call_origin, positional_arguments, named_arguments)
		);

		CallArguments call_arguments{
			.positional_arguments = std::move(positional_arguments),
			.named_arguments      = std::move(named_arguments),
		};
		CallPstOrigin pst_origin{
			.whole_call_origin = whole_call_origin,
			.callee_origin     = pstOrigin(callee_element),
			.arguments_origin  = std::move(arguments_origin),
		};

		UNPACK_QRESULT(
			const auto resolved_candidates =,
			resolveFunctionTemplates(ctx, candidates, call_arguments, whole_call_origin)
		);

		// Resolve overloads and construct call expression
		auto overload_resolution_qresult
		    = doOverloadResolution(ctx, resolved_candidates, call_arguments, pst_origin);
		UNPACK_QRESULT(auto overload_resolution_result =, overload_resolution_qresult);
		const auto [callee_sym, argument_origin, coercions] = std::move(overload_resolution_result);

		return constructCallExpr(
			ctx, callee_sym, pst_origin, std::move(call_arguments), argument_origin, coercions
		);
	}

	namespace {
		class IndirectCallArgumentCountError final: public dia::MessageWithCodeFragmentAndCause {
			dia::Metadata getMetadata() const final {
				return { .template_type = "message",
				         .type          = "error",
				         .family        = "type_check",
				         .name          = "indirect_call_argument_count" };
			}

		public:
			IndirectCallArgumentCountError(dia::StablePosition source_position):
				  MessageWithCodeFragmentAndCause(source_position) {}
		};

		class IndirectCallNamedArgumentError final: public dia::MessageWithCodeFragmentAndCause {
			dia::Metadata getMetadata() const final {
				return { .template_type = "message",
				         .type          = "error",
				         .family        = "type_check",
				         .name          = "indirect_call_named_argument" };
			}

		public:
			IndirectCallNamedArgumentError(dia::StablePosition source_position):
				  MessageWithCodeFragmentAndCause(source_position) {}
		};
	}

	query::QResult<Box<Expr>> processIndirectCall(
		query::Context&              ctx,
		Box<Expr>                    callee,
		ElementOrigin                whole_call_origin,
		pst::Access<pst::expr::Call> call_expr
	) {
		if (callee->expression_type.getType().getKind() != tsh::Kind::Function
		    or tsh::FunctionAbstractType(callee->expression_type.getType()).getFunctionKind()
		           == tsh::FunctionKind::TypeOperator) {
			ctx.log<CallNotCallableError>(
				call_expr->getStablePosition(),
				makeBox<InteractiveType>(ctx, callee->expression_type.getValueType())
			);
			return query::Failed();
		}

		const tsh::FunctionAbstractType function_type   = callee->expression_type.getType();
		const auto&                     parameter_types = function_type.getParameterTypes();

		if (callee->expression_type.getValueType().getRefKind() != tsh::ReferenceKind::Direct) {
			auto direct_callee = coercions::coerceFromBox(
				ctx,
				std::move(callee),
				tsh::ValueType<>::direct(function_type),
				call_expr->getStablePosition()
			);
			UNPACK_QRESULT_MOVE(callee =, direct_callee);
		}

		const auto args           = unlockCallArgs(ctx, call_expr);
		usize      argument_count = 0;
		for (const auto& arg: args) {
			if (arg->isNamedArg()) {
				ctx.log<IndirectCallNamedArgumentError>(arg->getStablePosition());
				return query::Failed();
			}
			argument_count++;
		}

		if (argument_count != parameter_types.size()) {
			ctx.log<IndirectCallArgumentCountError>(call_expr->getStablePosition());
			return query::Failed();
		}

		std::vector<Box<Expr>> arguments;
		arguments.reserve(argument_count);
		for (usize index = 0; const auto& arg: args) {
			auto arg_result = subExprFromPSTWithType(
				ctx,
				unlockOrFail(ctx, arg->getArg().unlock(ctx)->getExpr()),
				parameter_types.at(index++)
			);
			UNPACK_QRESULT_MOVE(auto arg_expr =, arg_result);
			arguments.push_back(std::move(arg_expr));
		}

		return Box<Expr>(
			makeBox<CallExpr>(ctx, whole_call_origin, std::move(callee), std::move(arguments))
		);
	}

	namespace {
		/**
		 * @brief Common part of @p processMethodCall and @p processBracketOperatorCall, which only
		 * differ in what the callee of the call is.
		 *
		 * @param whole_call_origin The origin of the whole call, including `self`.
		 * @param callee_origin The origin of the called method, like the `foo` of `object.foo(10)`
		 * or the `[10]` of `object[10]`.
		 */
		query::QResult<Box<Expr>> processMethodCallWithOrigins(
			query::Context&              ctx,
			const std::vector<SymID>&    candidates,
			ElementOrigin                whole_call_origin,
			ElementOrigin                callee_origin,
			pst::Access<pst::expr::Call> call_expr,
			Box<Expr>                    self_arg
		) {
			// Unwrap and validate call arguments.
			std::vector<Box<Expr>>                          positional_arguments;
			std::vector<std::tuple<base::StrID, Box<Expr>>> named_arguments;
			UNPACK_QRESULT(
				auto arguments_origin =,
				fillCallArgs(
					ctx, call_expr, whole_call_origin, positional_arguments, named_arguments
				)
			);
			arguments_origin.insert(arguments_origin.begin(), self_arg->origin);
			positional_arguments.insert(positional_arguments.begin(), std::move(self_arg));

			CallArguments call_arguments{
				.positional_arguments = std::move(positional_arguments),
				.named_arguments      = std::move(named_arguments),
			};
			CallPstOrigin pst_origin{
				.whole_call_origin = whole_call_origin,
				.callee_origin     = callee_origin,
				.arguments_origin  = std::move(arguments_origin),
			};

			// Resolve overloads and construct call expression. Every candidate is a method, so
			// `self` may be implicitly taken by `ref`.
			auto overload_resolution_qresult
			    = doOverloadResolution(ctx, candidates, call_arguments, pst_origin, candidates);
			UNPACK_QRESULT(auto overload_resolution_result =, overload_resolution_qresult);
			const auto [callee_sym, argument_origin, coercions]
			    = std::move(overload_resolution_result);

			return constructCallExpr(
				ctx, callee_sym, pst_origin, std::move(call_arguments), argument_origin, coercions
			);
		}
	}

	query::QResult<Box<Expr>> processMethodCall(
		query::Context&               ctx,
		const std::vector<SymID>&     candidates,
		pst::Access<pst::LangElement> callee_element,
		pst::Access<pst::expr::Call>  call_expr,
		Box<Expr>                     self_arg
	) {
		auto whole_call_origin
		    = pstOriginOrdered(pstOriginOrdered(self_arg->origin, callee_element), call_expr);
		return processMethodCallWithOrigins(
			ctx,
			candidates,
			whole_call_origin,
			pstOrigin(callee_element),
			call_expr,
			std::move(self_arg)
		);
	}

	auto findBracketOperatorCandidates(
		query::Context&              ctx,
		const CRef<Expr>             self_arg,
		const base::StrID            name,
		pst::Access<pst::expr::Call> call_expr
	) -> query::QResult<std::vector<SymID>> {
		const auto self_type = self_arg->expression_type.getType();
		if (self_type.getKind() != tsh::Kind::Class) return std::vector<SymID>{};

		const auto lookup_qresult = HInterface::ofTypeInstance(self_type).lookup(
			ctx, name, { .accessing_scope = ctx.query<QueryPrimaryCodeScopeFor>({ call_expr }) }
		);
		UNPACK_QRESULT_CREF(CRef<LookupResult> lookup_result = &, lookup_qresult);

		// The operators exist, but none of them can be used here.
		if (lookup_result->isEmpty() && lookup_result->hasInaccessible()) {
			auto msg = makeBox<InaccessibleSymbolLookupError>(call_expr->getStablePosition());
			for (const LookupPath& hidden: lookup_result->inaccessible) {
				if_opt_some(getSymRef(hidden.leaf())->maybePstElement(), pst_elem) {
					auto decl_pos = pst_elem.unlock(ctx)->getStablePosition();
					msg->addAttachedMessage(makeBox<InaccessibleDeclarationNote>(decl_pos));
				}
			}
			ctx.log(std::move(msg));
			return query::Failed();
		}

		return lookup_result->leaves();
	}

	query::QResult<Box<Expr>> processBracketOperatorCall(
		query::Context&              ctx,
		const std::vector<SymID>&    candidates,
		pst::Access<pst::expr::Call> call_expr,
		Box<Expr>                    self_arg
	) {
		auto whole_call_origin = pstOriginOrdered(self_arg->origin, call_expr);
		return processMethodCallWithOrigins(
			ctx, candidates, whole_call_origin, pstOrigin(call_expr), call_expr, std::move(self_arg)
		);
	}

	query::QResult<Box<Expr>> processBinaryOperatorCall(
		query::Context&           ctx,
		const std::vector<SymID>& candidates,
		const std::vector<SymID>& method_candidates,
		Box<Expr>                 lhs,
		Box<Expr>                 rhs,
		ElementOrigin             op_origin
	) {
		// Obtain the call source positions
		const auto lhs_origin = lhs->origin;
		const auto rhs_origin = rhs->origin;

		const auto whole_call_origin = elementOriginOrdered(lhs->origin, rhs->origin);

		const CallPstOrigin pst_origin{
			.whole_call_origin = whole_call_origin,
			.callee_origin     = op_origin,
			.arguments_origin  = { lhs_origin, rhs_origin },
		};
		CallArguments call_arguments{};
		call_arguments.positional_arguments.emplace_back(std::move(lhs));
		call_arguments.positional_arguments.emplace_back(std::move(rhs));

		// Resolve overloads and construct call expression.
		// An operator method may take both `self` and the right-hand side by `ref`.
		auto overload_resolution_qresult = doOverloadResolution(
			ctx,
			candidates,
			call_arguments,
			pst_origin,
			method_candidates,
			OverloadCoercionMode::ImplicitRefOfAll,
			true
		);
		UNPACK_QRESULT(auto overload_resolution_result =, overload_resolution_qresult);
		const auto [callee_sym, argument_origin, coercions] = std::move(overload_resolution_result);

		// Now construct the expression.
		// If the function is a builtin operator, we use special
		// handling which may not be simply a single function call.
		// Note: this does not include numeric operators on numeric arguments,
		// as that case is handled earlier, before considering overload resolution.
		// @TODO: numeric operators are now handled here
		if (getSymRef(callee_sym)->getGeneratedDataOpt<defgen::BuiltinOperator>().has_value()) {
			return constructHOUTBuiltinOpExpr(
				ctx, pst_origin, callee_sym, std::move(call_arguments), coercions
			);
		}

		// Otherwise, we construct a normal function call expression.
		return constructCallExpr(
			ctx, callee_sym, pst_origin, std::move(call_arguments), argument_origin, coercions
		);
	}

	query::QResult<Box<Expr>> processUnaryOperatorCall(
		query::Context&                        ctx,
		const std::vector<SymID>&              candidates,
		const std::vector<SymID>&              method_candidates,
		Box<Expr>                              inner,
		ElementOrigin                          op_origin,
		HOUTFunctionDeclaration::Operatoriness operatoriness
	) {
		CORE_ASSERT(
			operatoriness == HOUTFunctionDeclaration::Operatoriness::Prefix
		        || operatoriness == HOUTFunctionDeclaration::Operatoriness::Suffix,
			"Given operatoriness must be either prefix or suffix."
		);
		// Obtain the call source positions
		const auto inner_origin = inner->origin;
		const auto whole_call_origin
		    = operatoriness == HOUTFunctionDeclaration::Operatoriness::Prefix
		        ? elementOriginOrdered(op_origin, inner_origin)
		        : elementOriginOrdered(inner_origin, op_origin);
		const CallPstOrigin pst_origin{
			.whole_call_origin = whole_call_origin,
			.callee_origin     = op_origin,
			.arguments_origin  = { inner_origin },
		};
		CallArguments call_arguments{};
		call_arguments.positional_arguments.emplace_back(std::move(inner));

		// Resolve overloads and construct call expression
		auto overload_resolution_qresult
		    = doOverloadResolution(ctx, candidates, call_arguments, pst_origin, method_candidates);
		UNPACK_QRESULT(auto overload_resolution_result =, overload_resolution_qresult);
		const auto [callee_sym, argument_origin, coercions] = std::move(overload_resolution_result);

		// Now construct the expression.
		// If the function is a builtin operator, we use special
		// handling which may not be simply a single function call.
		if (getSymRef(callee_sym)->getGeneratedDataOpt<defgen::BuiltinOperator>().has_value()) {
			return constructHOUTBuiltinOpExpr(
				ctx, pst_origin, callee_sym, std::move(call_arguments), coercions
			);
		}

		// Otherwise, we construct a normal function call expression.
		return constructCallExpr(
			ctx, callee_sym, pst_origin, std::move(call_arguments), argument_origin, coercions
		);
	}
}
