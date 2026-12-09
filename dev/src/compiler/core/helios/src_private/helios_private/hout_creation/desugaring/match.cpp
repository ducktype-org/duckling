// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "match.hpp"

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/expr_holders.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/match_case.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/patterns/patterns.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/hout/origin.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/coercions/value_source.hpp>
#include <helios/tsh/types.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/hout_creation/expressions/coercions/coercions.hpp>
#include <helios_private/hout_creation/expressions/hout_of_subexpr.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/hout_creation/shorthands/shorthands.hpp>
#include <helios_private/pst_layer/unlock_or_fail.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/optional.hpp>

#include <diagnostic/placeholder.hpp>

#include <algorithm>
#include <vector>

namespace compiler::helios::desugaring {
	using code::shorthands::Shorthand;
	using code::shorthands::withOrigin;

	namespace {
		template<typename... MsgParts>
		void logNYI(query::Context& ctx, dia::StablePosition position, MsgParts&&... what) {
			ctx.log<dia::NotYetImplementedCodeError>(
				base::strConcat(std::forward<MsgParts>(what)...), position
			);
		}

		template<typename... MsgParts>
		void logError(query::Context& ctx, dia::StablePosition position, MsgParts&&... what) {
			ctx.log<dia::PlaceholderError>(
				base::strConcat(std::forward<MsgParts>(what)...), position
			);
		}

		template<typename... MsgParts>
		void logWarning(query::Context& ctx, dia::StablePosition position, MsgParts&&... what) {
			ctx.log<dia::PlaceholderWarning>(
				base::strConcat(std::forward<MsgParts>(what)...), position
			);
		}

		class MatchSubject final {
		public:
			Box<code::Expr>          expr;
			tsh::ValueType<>         whole_type;
			bool                     moves_ownership;
			tsh::VariantAbstractType variant;
			usize                    num_alternatives;
		};

		/**
		 * @brief Validate if the match subject is correct.
		 * @return The validated subject: the (possibly coerced) expression, its type, its variant
		 * type and whether the match takes the ownership of it.
		 */
		query::QResult<MatchSubject> validateMatchSubject(
			query::Context& ctx, Box<code::Expr> expr, dia::StablePosition pos
		) {
			auto type = expr->expression_type.getValueType();
			if (type.getRefKind() == tsh::ReferenceKind::Box) {
				logError(
					ctx,
					pos,
					"`match` cannot look through a box. Got `",
					type.sourceTypeName(ctx),
					"`."
				);
				return query::Failed();
			}
			if (type.getType().getKind() != tsh::Kind::Variant) {
				logNYI(
					ctx, pos, "`match` on a non-variant type. Got `", type.sourceTypeName(ctx), "`."
				);
				return query::Failed();
			}
			// The coercion into the subject's own type looks like a no-op, but it is the check that
			// makes `match (v)` on an owning variant report "use `copy` or `move`" if the type is
			// not trivially copyable.
			UNPACK_QRESULT_MOVE(
				auto return_expr =, coercions::coerceFromBox(ctx, std::move(expr), type, pos)
			);

			bool moves_ownership                  = type.getRefKind() == tsh::ReferenceKind::Direct;
			tsh::VariantAbstractType variant_type = type.getType();
			usize                    num_alternatives = variant_type.getUnderlyingTypes().size();
			return {
				std::move(return_expr), type, moves_ownership, variant_type, num_alternatives,
			};
		}

		/**
		 * @brief Validate the match case type constraint.
		 * @return The alternative index of the type.
		 */
		query::QResult<usize> validateMatchCaseConstraint(
			query::Context&         ctx,
			const MatchSubject&     match_subject,
			const tsh::ValueType<>& constraint,
			dia::StablePosition     pos
		) {
			if (not match_subject.moves_ownership
			    and constraint.getRefKind() == tsh::ReferenceKind::Box) {
				ctx.log<dia::PlaceholderError>(
					"This `match` only borrows its subject, so a case cannot take a `box` payload "
					"out of it.",
					pos,
					"Bind it with `ref` instead, or hand the variant over with `move`."
				);
				return query::Failed();
			}

			const auto& alternatives = match_subject.variant.getUnderlyingTypes();

			base::Optional<usize> found_index;

			for (usize i = 0; i < alternatives.size(); i++) {
				// If the subject moves ownership, the case type has to be exactly the same.
				if (match_subject.moves_ownership) {
					if (alternatives[i] == constraint) {
						found_index = i;
						break;
					}
				} else if (alternatives[i].getType() == constraint.getType()) {
					found_index = i;
					break;
				}
			}

			if (found_index.empty()) {
				if (match_subject.moves_ownership) {
					auto error_msg = makeBox<dia::PlaceholderError>(
						base::strConcat(
							"Failed to find the alternative of the variant for `",
							constraint.sourceTypeName(ctx),
							"`. The type has to match exactly the variant alternative."
						),
						pos
					);
					if (match_subject.expr->expression_type.getValueCategory().mustMove())
						error_msg->addAttachedMessage(makeBox<dia::PlaceholderNote>(
							"You can also pass the expression by reference by adding `&` prefix.",
							match_subject.expr->origin.getStablePosition()
						));
					ctx.log(std::move(error_msg));
				} else {
					logError(
						ctx,
						pos,
						"Failed to find the alternative of the variant for `",
						constraint.sourceTypeName(ctx),
						"`."
					);
				}

				return query::Failed();
			}

			auto index = found_index.value();

			// Note: we don't do here an actual coercion of some expression (it is done in MIR
			// by adding `derefs` manually) but we check here if the coercion done in MIR is
			// valid, so we must construct a proxy expression type.
			auto source_type = alternatives[index];

			// If the subject moves ownership we keep the original ref kind of the variant
			// alternative. If not, then the cases coerce from ref type (subject is also a
			// reference) and we check here if adding "deref" will be valid. The "derefs" are
			// added in MIR.
			// The reference to the variant payload is writable if the subject is. A `ref` subject
			// gives its own access, any other subject gives the access of its place.
			if (not match_subject.moves_ownership)
				source_type = source_type.toRef(
					match_subject.whole_type.getViewAccess().copyValueOr(tsh::viewAccessOfPlace(
						match_subject.expr->expression_type.getValueCategory().getPlaceAccess()
					))
				);

			const auto coercion = coercions::validCoercionOf(
				ctx,
				tsh::coercions::ValueSource::singleValueSource({
					source_type,
					match_subject.expr->expression_type.getValueCategory(),
				}),
				constraint,
				pos
			);
			if (coercion.hasFailed()) return query::Failed();
			return index;
		}

		/**
		 * @brief A lowered case, kept until the type the cases agree on is known.
		 */
		struct LoweredCase final {
			base::Optional<usize>            alternative_index;
			base::Optional<tsh::ValueType<>> constraint;
			base::Optional<SymID>            binding;
			Box<code::Expr>                  result;
			dia::StablePosition              position;
		};
	}

	query::QResult<Box<code::Expr>> desugarMatch(
		query::Context& ctx, pst::Access<pst::expr::MatchExpr> match_expr
	) {
		const Shorthand s{ ctx };
		const auto      match_position = match_expr->getStablePosition();
		auto            subject_pst    = match_expr->getValueToMatch().unlock(ctx);

		UNPACK_QRESULT_MOVE(
			auto subject_hout =, code::subExprFromPST(ctx, unlockOrFail(ctx, subject_pst->getExpr()))
		);
		UNPACK_QRESULT_MOVE(
			auto subject =,
			validateMatchSubject(ctx, std::move(subject_hout), subject_pst->getStablePosition())
		);

		// Lower all cases. The results are kept aside until every case has been lowered,
		// because the type the cases agree on is only known once all of them are in.
		std::vector<LoweredCase>            lowered_cases;
		base::Optional<tsh::ValueType<>>    common_type;
		base::Optional<tsh::ValueType<>>    literal_type;
		std::vector<bool>                   covered(subject.num_alternatives, false);
		bool                                has_wildcard = false;
		base::Optional<dia::StablePosition> wildcard_position;

		for (auto match_case_locked: match_expr->getCases()) {
			const auto match_case    = match_case_locked.unlock(ctx);
			const auto case_position = match_case->getStablePosition();
			auto       flow          = match_case->getPattern().unlock(ctx);

			// The wildcard always matches, so the lowering enters it unconditionally and never
			// reaches whatever is listed after it.
			if_opt_some(wildcard_position, position) {
				logWarning(
					ctx,
					case_position,
					"This `case` is never entered, because the wildcard `case _` above it always "
					"matches. The wildcard has to be the last case."
				);
				ctx.log<dia::PlaceholderNote>("The wildcard case is here.", position);
			}

			if (flow->getAsIdentifier().has_value()) {
				logNYI(ctx, case_position, "`as` bindings in match patterns.");
				return query::Failed();
			}

			auto branches = match_case->getBranches();
			if (branches.size() != 1 || branches.front().condition.has_value()) {
				logNYI(ctx, case_position, "Guarded match case branches (`case ... if ...`).");
				return query::Failed();
			}

			// Resolve the pattern: binding with a constraint, constrained wildcard, or
			// a plain wildcard.
			auto pattern    = flow->getPattern().unlock(ctx);
			auto constraint = flow->getTypeConstraint();

			base::Optional<usize>            alternative_index;
			base::Optional<SymID>            binding_sym;
			base::Optional<tsh::ValueType<>> constraint_type;

			if (auto binding_opt = pattern.dynamicCast<pst::BindingPattern>()) {
				if (!constraint.has_value()) {
					logNYI(
						ctx,
						case_position,
						"Match pattern bindings without a type constraint (`case x : T`)."
					);
					return query::Failed();
				}
				binding_sym = ctx.query<QuerySymbolFromPST>({ binding_opt.value() }).valueOrThrow();
			} else if (not pattern.dynamicCast<pst::WildcardPattern>().has_value()) {
				logNYI(
					ctx,
					case_position,
					base::strConcat("Match pattern kind: ", pattern->elementType(), ".")
				);
				return query::Failed();
			}


			if (constraint.has_value()) {
				auto pst_expr = constraint.value().unlock(ctx)->getExpr().unlock(ctx);
				UNPACK_QRESULT(auto constraint_ctv =, getTypeCTVFromPST(ctx, pst_expr));
				constraint_type = constraint_ctv.get<tsh::ValueType<>>().value();

				UNPACK_QRESULT(
					alternative_index =,
					validateMatchCaseConstraint(
						ctx, subject, constraint_type.value(), pst_expr->getStablePosition()
					)
				);
				if (covered[alternative_index.value()]) {
					logError(
						ctx,
						case_position,
						"Alternative `",
						constraint_type.value().sourceTypeName(ctx),
						"` is matched by more than one case."

					);
					return query::Failed();
				}
				covered[alternative_index.value()] = true;
			} else {
				has_wildcard                     = true;
				wildcard_position                = case_position;
				auto not_covered_with_destructor = [&] -> base::Optional<tsh::ValueType<>> {
					auto& alternatives = subject.variant.getUnderlyingTypes();
					for (usize i{ 0 }; i < subject.num_alternatives; i++) {
						if (covered[i]) continue;

						if (not alternatives[i].isTriviallyDestructible(ctx))
							return alternatives[i];
					}
					return {};
				};
				if (subject.moves_ownership) {
					if_opt_some(not_covered_with_destructor(), alternative) {
						ctx.log<dia::PlaceholderError>(
							base::strConcat(
								"A bare `case _` binds nothing, so the payload it covers would "
								"never be destroyed, and the alternative `",
								alternative.sourceTypeName(ctx),
								"` it covers has a destructor."
							),
							case_position,
							base::strConcat(
								"Give it its own case, or constrain this one with `case _ : ",
								alternative.sourceTypeName(ctx),
								"`."
							)
						);
						return query::Failed();
					}
				}
			}
			auto result_holder = branches.front().result.unlock(ctx);
			UNPACK_QRESULT_MOVE(
				auto result =, code::subExprFromPST(ctx, unlockOrFail(ctx, result_holder->getExpr()))
			);

			// A match yields one value, so every case has to agree on its type. There is no
			// common-type inference, so anything else is an error the user has to resolve.
			// A case that never produces a value is an exception: it carries no type of its own,
			// so it is left out of the vote and coerced to whatever the others settle on.
			// So is a numeric literal, which converts into the type of the others when it fits.
			const auto result_type = result->expression_type.getValueType();
			if (coercions::isNumericLiteralExpr(*result)) {
				if (!literal_type.has_value()) literal_type = result_type;
			} else if (result_type.getType().getKind() != tsh::Kind::Void) {
				if (!common_type.has_value()) common_type = result_type;
				if (common_type.value() != result_type) {
					logError(
						ctx,
						case_position,
						"All `match` cases have to be of the same type, but this one is `",
						result_type.sourceTypeName(ctx),
						"` while an earlier one is `",
						common_type.value().sourceTypeName(ctx),
						"`."
					);
					return query::Failed();
				}
			}

			UNPACK_QRESULT_MOVE(
				result =,
				coercions::coerceFromBox(
					ctx, std::move(result), result_type, result_holder->getStablePosition()
				)
			);

			lowered_cases.push_back(LoweredCase{ .alternative_index = alternative_index,
			                                     .constraint        = constraint_type,
			                                     .binding           = binding_sym,
			                                     .result            = std::move(result),
			                                     .position = result_holder->getStablePosition() });
		}

		const auto covered_count = static_cast<usize>(std::ranges::count(covered, true));
		if (!has_wildcard && covered_count < subject.num_alternatives) {
			ctx.log<dia::PlaceholderError>(
				base::strConcat(
					"`match` is not exhaustive: it covers ",
					covered_count,
					" of ",
					subject.num_alternatives,
					" alternatives and has no wildcard (`case _`)."
				),
				match_position
			);
			return query::Failed();
		}

		// When only numeric literals produce a value, the first one decides the type of the match.
		// When every case returns void, the match itself never produces a value either.
		if (common_type.empty()) common_type = literal_type;
		if (common_type.empty()) common_type = tsh::ValueType<>::direct(tsh::getVoidType());

		// The cases that never produce a value (`void`) are coerced to the type the others
		// agreed on. Type `void` is uninhabited, so the coercion only reconciles the types:
		// it lowers to nothing at all, and control never reaches it. A numeric literal is
		// converted at compile time, and it is an error when its value does not fit.
		std::vector<code::MatchExpr::Case> cases;
		cases.reserve(lowered_cases.size());
		for (auto& lowered: lowered_cases) {
			auto result = std::move(lowered.result);
			if (result->expression_type.getValueType() != common_type.value()) {
				auto coerced = coercions::coerceFromBox(
					ctx, std::move(result), common_type.value(), lowered.position
				);
				if (coerced.hasFailed()) return query::Failed();
				result = std::move(coerced).valueOrThrow();
			}

			cases.emplace_back(Shorthand::matchCase(
				lowered.alternative_index, lowered.constraint, lowered.binding, std::move(result)
			));
		}

		return Box<code::Expr>(withOrigin(
			code::pstOrigin(match_expr), s.matchExpr(std::move(subject.expr), std::move(cases))
		));
	}
}
