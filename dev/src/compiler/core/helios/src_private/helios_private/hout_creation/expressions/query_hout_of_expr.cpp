// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "query_hout_of_expr.hpp"

#include "coercions/coercions.hpp"
#include "coercions/errors.hpp"
#include "hout_of_subexpr.hpp"
#include "numeric_literals.hpp"

#include <ctv/ctv.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/all_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/format_string_sub_elements/format_sub_expression.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/format_string_sub_elements/format_sub_string.hpp>
#include <frontend/pst_parser/visitors/pst_expr_visitor.hpp>
#include <helios/attributes/builtins.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/lang_primitives.hpp>
#include <helios/tsh/queries.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/read_only_view.hpp>
#include <helios/tsh/value_category.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/errors/dia_interactive_elements.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/definition_generation/copy_constructors.hpp>
#include <helios_private/hout_creation/definition_generation/to_string_methods.hpp>
#include <helios_private/hout_creation/desugaring/match.hpp>
#include <helios_private/hout_creation/expressions/casts.hpp>
#include <helios_private/hout_creation/expressions/chain_expr.hpp>
#include <helios_private/hout_creation/expressions/operators.hpp>
#include <helios_private/hout_creation/hout_stmt_compilation.hpp>
#include <helios_private/hout_creation/shorthands/shorthands.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/pst_layer/unlock_or_fail.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/extend_cpp/vector_utils.hpp>
#include <base/pointers/box.hpp>

#include <diagnostic/core/diagnostic_arguments.hpp>
#include <diagnostic/placeholder.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_cache_macros.hpp>
#include <query_framework/standard_query/query_impl.hpp>

namespace compiler::helios::code {

	namespace {
		using namespace shorthands;

		/**
		 * @brief This error message is used when there is a string literal with escape sequences
		 * that failed to parse.
		 */
		class UnknownEscapeSequenceError final: public dia::MessageWithCodeFragmentAndCause {
			dia::Metadata getMetadata() const final {
				return { .template_type = "message",
				         .type          = "error",
				         .family        = "parser",
				         .name          = "unknown_escape_sequence" };
			}

			class SupportedEscapeSequencesDocs final: public dia::MessageBase {
				dia::Metadata getMetadata() const final {
					return { .template_type = "message",
					         .type          = "docs",
					         .family        = "expressions",
					         .name          = "supported_escape_sequences" };
				}

			public:
				SupportedEscapeSequencesDocs(): MessageBase() {}
			};

		public:
			UnknownEscapeSequenceError(dia::StablePosition source_position, std::string sequence):
				  MessageWithCodeFragmentAndCause(source_position) {
				addArgument<dia::TextArgument>("sequence", std::move(sequence));
				addAttachedMessage(makeBox<SupportedEscapeSequencesDocs>());
			}
		};

		/**
		 * @brief This error message is used when a character literal contains more than one
		 * character.
		 */
		class InvalidCharacterLiteralError final: public dia::MessageWithCodeFragment {
			dia::Metadata getMetadata() const final {
				return { .template_type = "message",
				         .type          = "error",
				         .family        = "parser",
				         .name          = "invalid_character_literal" };
			}

		public:
			explicit InvalidCharacterLiteralError(dia::StablePosition source_position):
				  MessageWithCodeFragment(source_position) {}
		};

		/**
		 * @brief Whether a value of @p type can be coerced into a type, like a type itself or a
		 * tuple of types.
		 */
		bool coercibleToType(query::Context& ctx, const tsh::ValueType<>& type) {
			const auto meta_type = tsh::ValueType<>::direct(tsh::getMetaType());
			return not ctx.query<tsh::coercions::QueryValueTypeCoercion>({ type, meta_type })
			               ->isRefused();
		}

		void getVariantSubExprsInPlace(
			query::Context&                                   ctx,
			pst::AccessLocked<pst::ExprElement>               expr,
			std::vector<pst::AccessLocked<pst::ExprElement>>& sub_exprs_append
		) {
			if (auto bin_op_opt = expr.unlock(ctx).dynamicCast<pst::expr::BinaryOperator>()) {
				auto bin_op = bin_op_opt.value();
				if (bin_op->getOperator().unlock(ctx)->unwrap() == lang_def::NamedOperator::Pipe) {
					getVariantSubExprsInPlace(ctx, bin_op->getLeftOperand(), sub_exprs_append);
					getVariantSubExprsInPlace(ctx, bin_op->getRightOperand(), sub_exprs_append);
				}
			} else {
				sub_exprs_append.emplace_back(expr);
			}
		}

		/**
		 * @brief Extracts sub expressions from a variant operator.
		 * This flattens PST `a | b | c` expression (only if there are no parenthesis).
		 */
		std::vector<pst::AccessLocked<pst::ExprElement>> getVariantSubExprs(
			query::Context& ctx, pst::Access<pst::expr::BinaryOperator> expr
		) {
			CORE_ASSERT(
				expr->getOperator().unlock(ctx)->unwrap() == lang_def::NamedOperator::Pipe,
				"Not a variant operator"
			);
			std::vector<pst::AccessLocked<pst::ExprElement>> sub_exprs;
			getVariantSubExprsInPlace(ctx, expr->getLeftOperand(), sub_exprs);
			getVariantSubExprsInPlace(ctx, expr->getRightOperand(), sub_exprs);
			return sub_exprs;
		}

		/**
		 * @brief Extracts the parameter type expressions of a function type from its PST
		 * parameters expression. A round group is the list of parameters (`()` has none, `(a)`
		 * has `a`, `(a, b)` has `a` and `b`), anything else is the only parameter.
		 */
		std::vector<pst::AccessLocked<pst::ExprElement>> getFunctionTypeParameterExprs(
			query::Context& ctx, pst::AccessLocked<pst::ExprElement> expr
		) {
			const auto unlocked = expr.unlock(ctx);
			if (unlocked.dynamicCast<pst::expr::UnitExpr>()) return {};
			auto round = unlocked.dynamicCast<pst::expr::RoundExpr>();
			if (!round.has_value()) return { expr };

			const auto inner = round.value()->getInner();
			auto       comma = inner.unlock(ctx).dynamicCast<pst::expr::Comma>();
			if (!comma.has_value()) return { inner };

			std::vector<pst::AccessLocked<pst::ExprElement>> parameters;
			for (auto parameter: comma.value()->getExpressions())
				parameters.emplace_back(parameter);
			return parameters;
		}

		/**
		 * Visitor that implements logic of creation of HOUT expressions from PST expressions.
		 */
		struct PstExprToHoutExprVisitor final: public pst::expr::PstExprVisitorPanicky {
			explicit PstExprToHoutExprVisitor(query::Context& ctx): ctx(ctx) {}

			query::Context& ctx;

			/**
			 * The "output" of the visitor.
			 */
			base::Optional<Box<Expr>> node;

			void visitUnitExpr(pst::Access<pst::expr::UnitExpr> elem) override {
				node = makeBox<LiteralUnitExpr>(ctx, pstOrigin(elem));
			}

			/**
			 * @brief Creates the numeric @p literal, which may be negative if @p sign says so.
			 * For a negative literal, @p origin and @p position also cover the `-`.
			 */
			void createNumericLiteral(
				pst::Access<pst::expr::ExprNumericValue> literal,
				const ElementOrigin&                     origin,
				const dia::StablePosition&               position,
				const LiteralSign                        sign
			) {
				auto parsed_numeric_value = fromExprNumericValue(ctx, literal, position, sign);

				// Error was logged in fromExprNumericValue.
				if (not parsed_numeric_value.has_value()) return;

				node = makeBox<LiteralNumericExpr>(ctx, origin, parsed_numeric_value.value());
			}

			void visitExprNumericValue(pst::Access<pst::expr::ExprNumericValue> stmt) override {
				createNumericLiteral(
					stmt, pstOrigin(stmt), stmt->getStablePosition(), LiteralSign::Positive
				);
			}

			void visitExprCharValue(pst::Access<pst::expr::ExprCharValue> stmt) override {
				const auto escaped_string  = stmt->getValue().value.strView();
				const auto unescape_result = base::unescapeString(escaped_string);
				match_optional(unescape_result) {
					opt_some(result) {
						if (result.value.size() == 1) {
							node
							    = makeBox<LiteralCharExpr>(ctx, pstOrigin(stmt), result.value.at(0));
						} else {
							ctx.log<InvalidCharacterLiteralError>(stmt->getStablePosition());
						}
					}
					opt_err(error) {
						ctx.log<UnknownEscapeSequenceError>(stmt->getStablePosition(), error.value);
					}
				}
			}

			void visitExprStrValue(pst::Access<pst::expr::ExprStrValue> stmt) override {
				const auto escaped_string  = stmt->getValue().value.strView();
				const auto unescape_result = base::unescapeString(escaped_string);
				match_optional(unescape_result) {
					opt_some(result) {
						node = makeBox<LiteralStringExpr>(
							ctx, pstOrigin(stmt), base::StrID(result.value)
						);
					}
					opt_err(error) {
						ctx.log<UnknownEscapeSequenceError>(stmt->getStablePosition(), error.value);
					}
				}
			}

			void visitExprFormatStrValue(pst::Access<pst::expr::ExprFormatStrValue> stmt) override {
				// Build the formatted string as `""` accumulated through a chain of by-value append
				//  `String("").append(part0).append(..)...append(partn).toString()`
				const auto append_sym = defgen::stringAppendMethodSym(ctx, false);

				const Shorthand s{ ctx };

				// Construct the expression, initially an empty String.
				Box<Expr> result_expr = s.litStrObj(base::StrID(""));
				bool      failed      = false;

				// - For each sub element
				for (auto sub_locked: stmt->getSubElements()) {
					const auto sub         = sub_locked.unlock(ctx);
					MBox<Expr> next_string = nullptr;

					// - Create the next string expression
					if (const auto substr = sub.dynamicCast<pst::FormatSubString>()) {
						// - If it's a string, take it as a literal, remember to unescape it
						const auto escaped_string  = substr.value()->getValue().value.strView();
						const auto unescape_result = base::unescapeString(escaped_string);
						match_optional(unescape_result) {
							opt_some(result) {
								next_string = s.litStrObj(base::StrID(result.value));
							}
							opt_err(error) {
								ctx.log<UnknownEscapeSequenceError>(
									stmt->getStablePosition(), error.value
								);
							}
						}
					} else if (const auto sub_expr = sub.dynamicCast<pst::FormatSubExpression>()) {
						// - If it's an expression, use its toString() method
						// - - Parse sub expression and gather data
						auto sub_expr_hout_qresult = subExprFromPST(
							ctx,
							unlockOrFail(ctx, sub_expr.value()->getExpr().unlock(ctx)->getExpr())
						);
						if (sub_expr_hout_qresult.hasFailed()) {
							failed = true;
							continue;
						}
						auto       sub_expr_hout = std::move(sub_expr_hout_qresult).valueOrThrow();
						const auto sub_expr_type = sub_expr_hout->expression_type.getType();
						const auto to_string_sym = defgen::toStringSymForType(ctx, sub_expr_type);

						// - - Correct for passing by copy or reference depending on type
						sub_expr_hout = s.prepToPassSelf(std::move(sub_expr_hout));

						// - - Create HOUT Expr. Both the call and its builtin `toString` callee
						// reference carry the substitution's (generated) origin.
						next_string = withOrigin(
							pstOrigin(sub).generatedFrom(),
							s.call(
								withOrigin(pstOrigin(sub).generatedFrom(), s.ident(to_string_sym)),
								std::move(sub_expr_hout)
							)
						);
					} else {
						CORE_UNREACHABLE();
					}

					if (failed or not next_string) {
						failed = true;
						continue;
					}

					// - Append the next string to the result.
					result_expr = withOrigin(
						pstOrigin(sub).generatedFrom(),
						s.call(
							withOrigin(pstOrigin(sub).generatedFrom(), s.ident(append_sym)),
							s.prepToPassSelf(std::move(result_expr)),
							std::move(next_string).toOptBox().value()
						)
					);
				}

				// If any sub-expression failed to be processed, fail the entire visit.
				if (failed) return;

				// The `append` chain yields a `ref String`; convert it to an owned `String` value
				// via `toString()`.
				const auto string_to_string_sym
				    = defgen::toStringSymForType(ctx, tsh::getStringType(ctx));
				result_expr = withOrigin(
					pstOrigin(stmt).generatedFrom(),
					s.call(
						withOrigin(pstOrigin(stmt).generatedFrom(), s.ident(string_to_string_sym)),
						s.prepToPassSelf(std::move(result_expr))
					)
				);

				node = std::move(result_expr);
			}

			void visitSuffixOperator(pst::Access<pst::expr::SuffixOperator> stmt) override {
				const auto op = stmt->getOperator().unlock(ctx);
				auto inner = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getExpr())).valueOrThrow();
				// If necessary, this is the place to handle any particularly tricky cases.
				// Currently, there are none.

				// After the tricky cases have been handled, execute standard procedures.
				node = resolveUnaryOperator(
					ctx,
					op->unwrap(),
					pstOrigin(op),
					std::move(inner),
					ctx.query<QueryPrimaryCodeScopeFor>({ stmt }),
					HOUTFunctionDeclaration::Operatoriness::Suffix
				);
			}

			/**
			 * @brief Creates the type `<operator> <operand>` of @p stmt. The operator is looked up
			 * by @p operator_name and must be a single constant holding a `typeoperator` value,
			 * like `refkind` in `template(T: type, refkind: typeoperator) fun f(x: refkind T)`.
			 */
			void applyRefKindOperator(
				pst::Access<pst::expr::PrefixOperator> stmt, base::StrID operator_name
			) {
				using TypeOperator = ctv::CompileTimeValue::TypeOperator;

				const SymID symbol
				    = HInterface::ofScopeWithParents(ctx.query<QueryPrimaryCodeScopeFor>({ stmt }))
				          .lookupExpectSingleSym(stmt->getStablePosition(), ctx, operator_name)
				          .valueOrThrow();

				TypeOperator type_operator = [&] {
					if (kind(symbol) != SymbolKind::Const) {
						ctx.log<dia::PlaceholderError>(
							base::strConcat("`", operator_name.strView(), "` must be a constant."),
							stmt->getStablePosition()
						);
						query::throwFailed();
					}
					auto ctv        = ctx.query<QueryConstValueOf>({ symbol }).valueOrThrow();
					auto typeop_opt = ctv.get<TypeOperator>();
					if_opt_none(typeop_opt) {
						ctx.log<dia::PlaceholderError>(
							base::strConcat(
								"`", operator_name.strView(), "` must be a `typeoperator`."
							),
							stmt->getStablePosition()
						);
						query::throwFailed();
					}
					return typeop_opt.value();
				}();
				variant_match(type_operator.kind) {
					variant_case(TypeOperator::Placeholder, pl) {
						using Placeholder  = tsh::TemplateDeductionPlaceholderAbstractType;
						auto operand_ctv   = getTypeCTVFromPST(ctx, stmt->getExpr()).valueOrThrow();
						const auto operand = operand_ctv.get<tsh::ValueType<>>().value();
						const auto placeholder
						    = ctx.query<tsh::QueryTemplateDeductionPlaceholderType>({
								.template_symbol  = pl.template_decl,
								.parameter_index  = pl.parameter_index,
								.placeholder_kind = Placeholder::RefKind{ .operand = operand },
							});
						node = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), placeholder);
						return;
					}
					variant_case_novalue(
						TypeOperator::Direct, TypeOperator::Ref, TypeOperator::Box
					) {
						auto operand = subExprFromPSTWithType(
										   ctx,
										   unlockOrFail(ctx, stmt->getExpr()),
										   tsh::ValueType<>::direct(tsh::getMetaType())
						)
						                   .valueOrThrow();


						if (base::holds<TypeOperator::Direct>(type_operator.kind)) {
							node = std::move(operand);
							return;
						}
						if (base::holds<TypeOperator::Ref>(type_operator.kind)) {
							node = makeBox<UnaryOperatorExpr>(
								ctx, pstOrigin(stmt), BuiltinUnary::Ref, std::move(operand)
							);
							return;
						}
						if (base::holds<TypeOperator::Box>(type_operator.kind)) {
							node = makeBox<UnaryOperatorExpr>(
								ctx, pstOrigin(stmt), BuiltinUnary::Box, std::move(operand)
							);
							return;
						}
					}
				}

				CORE_UNREACHABLE();
			}

			void visitPrefixOperator(pst::Access<pst::expr::PrefixOperator> stmt) override {
				const auto op = stmt->getOperator().unlock(ctx);

				if (op->unwrap() == lang_def::keywordToStr(lang_def::Keyword::FunPtr)) {
					ctx.log<dia::PlaceholderError>(
						"`funptr` must be followed by `-> <result type>`, for example "
						"`funptr(i64) -> ()`.",
						stmt->getStablePosition()
					);
					return;
				}

				if (op->unwrap() == lang_def::keywordToStr(lang_def::Keyword::RefKind)) {
					applyRefKindOperator(stmt, op->unwrap());
					return;
				}

				// A `-` before a numeric literal is a part of the literal. If not for that
				// values like `-128i8` couldn't be parsed since `128` does not fit into `i8`
				// (same for other INT_MIN flavours).
				if (op->unwrap() == lang_def::NamedOperator::Minus) {
					const auto literal
					    = stmt->getExpr().unlock(ctx).dynamicCast<pst::expr::ExprNumericValue>();
					if (literal.has_value() && canBeNegative(literal.value())) {
						createNumericLiteral(
							literal.value(),
							pstOrigin(stmt),
							stmt->getStablePosition(),
							LiteralSign::Negative
						);
						return;
					}
				}

				auto inner = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getExpr())).valueOrThrow();
				auto inner_type = inner->expression_type.getValueType();

				// Handle taking references
				if (op->unwrap() == lang_def::NamedOperator::Ampersand) {
					// @TODO: #1956 remove the check bellow.
					// This is a temporary check to prevent us from taking reference of types
					// that do not carry information.
					if (not inner_type.getType().carriesInformation(ctx)) {
						ctx.log<dia::NotYetImplementedCodeError>(
							"Taking reference of type that does not carry information is not "
							"supported yet.",
							stmt->getStablePosition()
						);
						return;  // failed
					}
					// @TODO: #3109 Take `unique`/`leaking` specifiers into consideration.
					if (not inner->expression_type.getValueCategory().addressable()) {
						// E.g. `&words.at(0)`: `at` already returns a `ref`, which is passed on
						// as it is.
						const bool is_reference
						    = inner_type.getRefKind() != tsh::ReferenceKind::Direct;
						ctx.log<dia::PlaceholderError>(
							"Tried to reference a temporary",
							stmt->getStablePosition(),
							is_reference ? base::strConcat(
											   "The value is a `",
											   inner_type.sourceTypeName(ctx),
											   "` already, so it can be passed without the `&`."
										   )
							             : ""
						);
						return;
					}
					node = makeBox<RefOfExpr>(ctx, pstOrigin(stmt), std::move(inner));
					return;
				}

				if (op->unwrap() == lang_def::NamedOperator::QuestionMark
				    and coercibleToType(ctx, inner_type)) {
					auto inner_as_type = coercions::coerceFromBox(
						ctx,
						std::move(inner),
						tsh::ValueType<>::direct(tsh::getMetaType()),
						stmt->getExpr().unlock(ctx)->getStablePosition()
					);
					if (inner_as_type.hasFailed()) return;
					node = makeBox<OptionalTypeConstructorExpr>(
						ctx, pstOrigin(stmt), std::move(inner_as_type).valueOrThrow()
					);
					return;
				}

				// Handle taking pointers. Unlike `&`, `ptrof` keeps the reference kind of the
				// operand, so `ptrof` of a `box T` place is a `ptr box T` addressing the box itself.
				if (op->unwrap() == lang_def::keywordToStr(lang_def::Keyword::Ptrof)) {
					// @TODO: #1956 remove the check below.
					// This is a temporary check to prevent us from taking the address of types
					// that do not carry information.
					if (not inner_type.getType().carriesInformation(ctx)) {
						ctx.log<dia::NotYetImplementedCodeError>(
							"Taking a pointer to a type that does not carry information is not "
							"supported yet.",
							stmt->getStablePosition()
						);
						return;  // failed
					}
					if (not inner->expression_type.getValueCategory().addressable()) {
						ctx.log<dia::PlaceholderError>(
							"Tried to take a pointer to a temporary", stmt->getStablePosition()
						);
						return;
					}
					node = makeBox<PtrOfExpr>(ctx, pstOrigin(stmt), std::move(inner));
					return;
				}

				// Handle dereferencing
				if (op->unwrap() == lang_def::NamedOperator::Multiply) {
					if (not(tsh::isPointerKind(inner_type.getType().getKind())
					        or inner_type.getRefKind() != tsh::ReferenceKind::Direct)) {
						ctx.log<dia::PlaceholderError>(
							"Tried to dereference an invalid type", stmt->getStablePosition()
						);
						return;
					}
					node = makeBox<DerefExpr>(ctx, pstOrigin(stmt), std::move(inner));
					return;
				}

				if (op->unwrap() == lang_def::keywordToStr(lang_def::Keyword::Move)) {
					// `move x` is only valid on an owned lvalue (a local variable).
					if (not inner->expression_type.getValueCategory().isMovableFrom()) {
						ctx.log<dia::PlaceholderError>(
							"`move` can only be applied to an owned local variable.",
							stmt->getStablePosition()
						);
						return;
					}

					if (inner->expression_type.getValueCategory().getCategory()
					    == tsh::PrimaryCategory::Temporary) {
						// The move is not needed, and should be discouraged.
						ctx.log<dia::PlaceholderError>(
							"A temporary is moved out of implicitly, `move` is not needed "
							"here.",
							stmt->getStablePosition()
						);
						return;
					}

					node = makeBox<MoveExpr>(ctx, pstOrigin(stmt), std::move(inner));
					return;
				}

				// Box creation
				if (op->unwrap() == lang_def::keywordToStr(lang_def::Keyword::New)) {
					const auto origin      = inner->origin.generatedFrom();
					const auto direct_type = inner->expression_type.getValueType().toDirect();

					auto value = coercions::coerceFromBox(
						ctx, std::move(inner), direct_type, stmt->getStablePosition(), {}
					);

					if (value.hasValue())
						node = makeBoxAllocCall(ctx, origin, std::move(value.valueOrPanic()));
					return;
				}

				// `copy x` produces an explicit copy of `x` via its copy constructor.
				if (op->unwrap() == lang_def::keywordToStr(lang_def::Keyword::Copy)) {
					const Shorthand s{ ctx };

					// `copy` always creates a direct value.
					// copy: T -> T
					// copy: ref T -> T
					// copy: box T -> T
					const bool is_indirect = inner_type.getRefKind() != tsh::ReferenceKind::Direct;
					const tsh::ValueType<> copied_type
					    = is_indirect ? inner_type.getPointeeValueType() : inner_type;

					// The copy may not copy out a `ref mut` out of a read-only view.
					const tsh::ExpressionType<> copied
					    = is_indirect ? tsh::dereferencedExpressionType(ctx, inner->expression_type)
					                  : inner->expression_type;
					if (tsh::copiesWriteAccessFromRef(ctx, copied)) {
						ctx.log<CopiesWriteAccessError>(
							stmt->getStablePosition(),
							makeBox<InteractiveType>(ctx, copied.getValueType())
						);
						return;
					}

					if (copied_type.isTriviallyCopyable(ctx)) {
						if (is_indirect) {
							// On a `ref` or a `box` the `copy` turns the value into a direct one.
							// It may change the behaviour of the code (e.g. which overload is
							// picked), so it is never reported as redundant here.
							node = s.deref(std::move(inner));
						} else {
							ctx.log<dia::PlaceholderWarning>(
								base::strConcat(
									"Type `",
									copied_type.sourceTypeName(ctx),
									"` is trivially copyable. No need to use the explicit `copy` "
									"keyword."
								),
								stmt->getStablePosition()
							);
							node = std::move(inner);
						}
						return;
					}
					if (not copied_type.getType().isCopyable(ctx)) {
						ctx.log<dia::PlaceholderError>(
							base::strConcat(
								"Type `", copied_type.sourceTypeName(ctx), "` cannot be copied."
							),
							stmt->getStablePosition()
						);
						return;
					}

					const auto abstract_type = copied_type.getType();
					const auto kind          = abstract_type.getKind();
					CORE_ASSERT(
						kind == tsh::Kind::Class or kind == tsh::Kind::StaticArray
					        or kind == tsh::Kind::Tuple or kind == tsh::Kind::Variant,
						"Tried to call a copy constructor of a type which shouldn't need one"
					);

					// The copy constructor takes a read-only `ref` and returns a direct value.
					// `refOf` turns every type into a reference (including ref/box because of
					// reference kind collapsing).
					node = s.call(
						s.ident(defgen::copyConstructorSymForType(ctx, abstract_type)),
						s.refOf(std::move(inner))
					);
					return;
				}

				// `copyof x` copies `x` while keeping its full ValueType (including reference kind).
				if (op->unwrap() == lang_def::keywordToStr(lang_def::Keyword::Copyof)) {
					const Shorthand s{ ctx };

					// copyof: T -> T
					// copyof: ref T -> ref T
					// copyof: box T -> box T
					if (tsh::copiesWriteAccessFromRef(ctx, inner->expression_type)) {
						ctx.log<CopiesWriteAccessError>(
							stmt->getStablePosition(),
							makeBox<InteractiveType>(ctx, inner->expression_type.getValueType())
						);
						return;
					}
					// `ValueType::isCopyable` answers this for the value as a whole: a `ref` is
					// always copyable (the reference is copied), while a `box` follows its pointee.
					if (not inner_type.isCopyable(ctx)) {
						ctx.log<dia::PlaceholderError>(
							base::strConcat(
								"Type `", inner_type.sourceTypeName(ctx), "` cannot be copied."
							),
							stmt->getStablePosition()
						);
						return;
					}

					node = s.copyValue(std::move(inner), pstOrigin(stmt).generatedFrom());
					return;
				}

				// After the tricky cases have been handled, execute standard procedures.
				node = resolveUnaryOperator(
					ctx,
					op->unwrap(),
					pstOrigin(op),
					std::move(inner),
					ctx.query<QueryPrimaryCodeScopeFor>({ stmt }),
					HOUTFunctionDeclaration::Operatoriness::Prefix
				);
			}

			void visitBlockExpr(pst::Access<pst::expr::BlockExpr> stmt) override {
				auto compiled = compileBlockExpr(ctx, stmt);
				if (compiled.hasFailed()) return;
				node = std::move(compiled).valueOrThrow();
			}

			void visitMatchExpr(pst::Access<pst::expr::MatchExpr> stmt) override {
				auto desugared = desugaring::desugarMatch(ctx, stmt);
				if (desugared.hasFailed()) return;
				node = std::move(desugared).valueOrThrow();
			}

			void visitBinaryOperator(pst::Access<pst::expr::BinaryOperator> stmt) override {
				// Handle explicit type conversions
				const auto op = stmt->getOperator().unlock(ctx);
				if (op->unwrap() == lang_def::NamedOperator::SingleArrow) {
					createFunctionType(stmt);
					return;
				}
				if (op->unwrap() == lang_def::NamedOperator::As) {
					auto value_expr = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getLeftOperand()))
					                      .valueOrThrow();
					auto type_ctv   = getTypeCTVFromPST(ctx, stmt->getRightOperand());
					auto value_type = type_ctv.valueOrThrow().get<tsh::ValueType<>>().value();

					node = castAs(ctx, std::move(value_expr), value_type, stmt);
					return;
				}

				auto lhs_res = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getLeftOperand()));
				if (lhs_res.hasFailed()) return;
				auto lhs = std::move(lhs_res).valueOrThrow();

				// Handle variant type construction
				if (op->unwrap() == lang_def::NamedOperator::Pipe
				    && coercibleToType(ctx, lhs->expression_type.getValueType())) {
					auto                   sub_exprs = getVariantSubExprs(ctx, stmt);
					std::vector<Box<Expr>> all_subtypes;

					const auto meta_type = tsh::ValueType<>::direct(tsh::getMetaType());

					for (auto sub_expr: sub_exprs) {
						auto sub_expr_hout = subExprFromPSTWithType(
							ctx, unlockOrFail(ctx, sub_expr), meta_type, op->getStablePosition()
						);
						if (sub_expr_hout.hasFailed()) return;
						all_subtypes.emplace_back(std::move(sub_expr_hout).valueOrThrow());
					}
					node = makeBox<VariantTypeConstructorExpr>(
						ctx, pstOrigin(stmt), std::move(all_subtypes)
					);
					return;
				}

				auto rhs_res = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getRightOperand()));
				if (rhs_res.hasFailed()) return;
				auto rhs = std::move(rhs_res).valueOrThrow();

				node = resolveBinaryOperator(
					ctx,
					op->unwrap(),
					pstOrigin(op),
					std::move(lhs),
					std::move(rhs),
					ctx.query<QueryPrimaryCodeScopeFor>({ stmt })
				);
			}

			void visitChainExpr(pst::Access<pst::expr::ChainExpr> chain_expr) override {
				node = fromChainExpr(ctx, chain_expr).valueOrThrow();
			}

			/**
			 * @brief Creates the function type `<parameters> -> <result>` of @p arrow. It is a
			 * raw function when the parameters are prefixed with `funptr`, otherwise a closure.
			 */
			void createFunctionType(pst::Access<pst::expr::BinaryOperator> arrow) {
				auto parameters_expr = arrow->getLeftOperand();
				auto kind            = tsh::FunctionKind::Closure;

				if (auto prefix
				    = parameters_expr.unlock(ctx).dynamicCast<pst::expr::PrefixOperator>();
				    prefix.has_value()
				    && prefix.value()->getOperator().unlock(ctx)->unwrap()
				           == lang_def::keywordToStr(lang_def::Keyword::FunPtr)) {
					parameters_expr = prefix.value()->getExpr();
					kind            = tsh::FunctionKind::Raw;
				}

				const ElementOrigin origin    = pstOrigin(arrow);
				const auto          meta_type = tsh::ValueType<>::direct(tsh::getMetaType());

				std::vector<Box<Expr>> parameters;
				for (auto parameter: getFunctionTypeParameterExprs(ctx, parameters_expr)) {
					auto parameter_hout
					    = subExprFromPSTWithType(ctx, unlockOrFail(ctx, parameter), meta_type);
					if (parameter_hout.hasFailed()) return;
					parameters.emplace_back(std::move(parameter_hout).valueOrThrow());
				}

				auto result = subExprFromPSTWithType(
					ctx, unlockOrFail(ctx, arrow->getRightOperand()), meta_type
				);
				if (result.hasFailed()) return;

				node = makeBox<FunctionTypeExpr>(
					ctx, origin, std::move(parameters), std::move(result).valueOrThrow(), kind
				);
			}

			void visitRoundExpr(pst::Access<pst::expr::RoundExpr> round_expr) override {
				round_expr->getInner().unlock(ctx)->acceptExprVisitor(*this);
			}

			void visitIdentifierLiteral(pst::Access<pst::expr::IdentifierLiteral> stmt) override {
				node = fromIdentifierLiteral(ctx, stmt).valueOrThrow();
			}

			void visitKeywordLiteral(pst::Access<pst::expr::KeywordLiteral> stmt) override {
				using enum tsh::IntegralAbstractType::Signedness;
				switch (stmt->getKeyword().unlock(ctx)->unwrap()) {
				// true, false:
				case pst::Keyword::True:
					node = makeBox<LiteralBoolExpr>(ctx, pstOrigin(stmt), true);
					break;
				case pst::Keyword::False:
					node = makeBox<LiteralBoolExpr>(ctx, pstOrigin(stmt), false);
					break;


				// types:
				case pst::Keyword::Bool:
					node = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getBoolType());
					break;

				case pst::Keyword::Char:
					node = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getCharType());
					break;

				case pst::Keyword::Str:
					node
					    = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getCharSliceType(ctx));
					break;

				case pst::Keyword::Type:
					node = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getMetaType());
					break;

				case pst::Keyword::TypeOperator:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getTypeOperatorType(ctx)
					);
					break;

				case pst::Keyword::Void:
					node = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getVoidType());
					break;

				case pst::Keyword::i128:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 128, Signed)
					);
					break;
				case pst::Keyword::i64:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 64, Signed)
					);
					break;
				case pst::Keyword::i32:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 32, Signed)
					);
					break;
				case pst::Keyword::i16:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 16, Signed)
					);
					break;
				case pst::Keyword::i8:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 8, Signed)
					);
					break;

				case pst::Keyword::u128:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 128, Unsigned)
					);
					break;
				case pst::Keyword::u64:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 64, Unsigned)
					);
					break;
				case pst::Keyword::u32:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 32, Unsigned)
					);
					break;
				case pst::Keyword::u16:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 16, Unsigned)
					);
					break;
				case pst::Keyword::u8:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getIntegralType(ctx, 8, Unsigned)
					);
					break;

				case pst::Keyword::f80:
					node
					    = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getFloatType(ctx, 80));
					break;
				case pst::Keyword::f128:
					node = makeBox<LiteralTypeExpr>(
						ctx, pstOrigin(stmt), tsh::getFloatType(ctx, 128)
					);
					break;
				case pst::Keyword::f64:
					node
					    = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getFloatType(ctx, 64));
					break;
				case pst::Keyword::f32:
					node
					    = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getFloatType(ctx, 32));
					break;
				case pst::Keyword::f16:
					node
					    = makeBox<LiteralTypeExpr>(ctx, pstOrigin(stmt), tsh::getFloatType(ctx, 16));
					break;
				default:
					ctx.log<dia::NotYetImplementedCodeError>(
						"Keyword not yet handled.", stmt->getStablePosition()
					);
					return;  // failed
				}
			}

			void visitComma(pst::Access<pst::expr::Comma> stmt) override {
				std::vector<Box<Expr>> expressions;
				for (auto ex: stmt->getExpressions()) {
					auto res = subExprFromPST(ctx, unlockOrFail(ctx, ex));
					if (res.hasFailed()) {
						// Error has occurred.
						return;
					}
					expressions.emplace_back(std::move(res).valueOrThrow());
				}
				node = makeBox<TupleExpr>(ctx, pstOrigin(stmt), std::move(expressions));
			}

			/**
			 * @brief Compiles `if const condition then if_true else if_false`, evaluating the
			 * condition at compile time and compiling only the taken branch.
			 *
			 * The branch that is not taken is never lowered to HOUT, so it may contain code
			 * that would not compile for the current instantiation.
			 */
			void compileConstTernary(pst::Access<pst::expr::Ternary> stmt) {
				auto condition = unlockOrFail(ctx, stmt->getCondition());
				auto taken     = getBoolCTVFromPST(ctx, condition);
				if (taken.hasFailed()) return;

				auto branch = taken.valueOrThrow() ? stmt->getIfTrue() : stmt->getIfFalse();
				auto result = subExprFromPST(ctx, unlockOrFail(ctx, branch));
				if (result.hasFailed()) return;

				node = std::move(result).valueOrThrow();
			}

			void visitTernary(pst::Access<pst::expr::Ternary> stmt) override {
				if (stmt->isConst()) {
					compileConstTernary(stmt);
					return;
				}

				const auto bool_type     = tsh::ValueType<>::direct(tsh::getBoolType());
				auto       condition_res = subExprFromPSTWithType(
					ctx, unlockOrFail(ctx, stmt->getCondition()), bool_type
				);
				auto if_true_res  = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getIfTrue()));
				auto if_false_res = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getIfFalse()));

				if (condition_res.hasFailed() or if_true_res.hasFailed() or if_false_res.hasFailed())
					return;

				auto condition = std::move(condition_res).valueOrThrow();
				auto if_true   = std::move(if_true_res).valueOrThrow();
				auto if_false  = std::move(if_false_res).valueOrThrow();

				// Both if-else-then branches must produce the same type (note that backend may
				// assume this). For now we just enforce it here by an error.
				// @TODO: #4029 In the future we might want to introduce some kind of common-type
				// and coerce all branches to common type.
				auto       true_type  = if_true->expression_type.getValueType();
				auto       false_type = if_false->expression_type.getValueType();
				const bool true_void  = true_type.getType().getKind() == tsh::Kind::Void;
				const bool false_void = false_type.getType().getKind() == tsh::Kind::Void;

				// @TODO: #4029 Proper common type logic.
				if (true_type != false_type and true_type.getRefKind() == tsh::ReferenceKind::Ref
				    and false_type.getRefKind() == tsh::ReferenceKind::Ref
				    and true_type.getType() == false_type.getType()) {
					const auto read_only     = true_type.toRef(tsh::ViewAccess::ReadOnly);
					auto       coerce_branch = [&](Box<Expr>& branch) {
						auto coerced = coercions::coerceFromBox(
							ctx, std::move(branch), read_only, stmt->getStablePosition()
						);
						if (coerced.hasFailed()) return false;
						branch = std::move(coerced).valueOrThrow();
						return true;
					};
					if (not coerce_branch(if_true) or not coerce_branch(if_false)) return;
					true_type  = read_only;
					false_type = read_only;
				}
				if (!true_void and !false_void and true_type != false_type) {
					ctx.log<dia::PlaceholderError>(
						base::strConcat(
							"Both branches of an `if ... then ... else ...` expression have to "
							"be of the same type, but the `then` branch is `",
							true_type.sourceTypeName(ctx),
							"` and the `else` branch is `",
							false_type.sourceTypeName(ctx),
							"`."
						),
						stmt->getStablePosition(),
						"Make both branches the same type, for example with an `as` cast or a "
						"typed literal like `1i64`."
					);
					return;
				}

				const auto result_type
				    = true_void ? if_false->expression_type : if_true->expression_type;
				node = makeBox<TernaryOperatorExpr>(
					result_type,
					pstOrigin(stmt),
					std::move(condition),
					std::move(if_true),
					std::move(if_false)
				);
			}

			void visitComparisonChain(pst::Access<pst::expr::ComparisonChain> stmt) override {
				using namespace ::std::views;

				auto  expr_count     = usize(stmt->numberOfSubExpressions());
				usize operator_count = expr_count - 1;

				std::vector<Box<Expr>> result_exprs;
				result_exprs.reserve(expr_count);
				for (usize i = 0; i < expr_count; ++i) {
					auto result = subExprFromPST(ctx, unlockOrFail(ctx, stmt->getSubExpr(i)));
					if (result.hasFailed()) return;
					result_exprs.push_back(std::move(result.valueOrThrow()));
				}

				// Comparison chain construction is unusual, because it reuses some of its
				// arguments. Thus, we need to appropriately construct ReusableExpr instances,
				// which we pass to operator resolution. The resolved expressions (binary
				// operators or calls) are then passed to the final ChainComparisonExpr.

				// The lhs argument of the comparison to be processed.
				auto lhs = std::move(result_exprs.at(0));
				// The scope of the entire expression.
				auto scope = ctx.query<QueryPrimaryCodeScopeFor>({ stmt });
				// The resolved comparisons.
				std::vector<Box<Expr>> comparisons;
				comparisons.reserve(operator_count);

				// Perform operator resolution for each operator in the chain. Reuse the
				// expressions which are between two operators. The last expressions is not
				// reused, but that's fine.
				for (usize op_idx = 0; op_idx < operator_count; op_idx++) {
					// clang-format off
					const auto op = stmt->getOperator(op_idx).unlock(ctx);
					// clang-format on

					auto rhs = makeBox<ReusableExpr>(ctx, std::move(result_exprs.at(op_idx + 1)));
					auto next_lhs = rhs->nextUse();

					comparisons.emplace_back(resolveBinaryOperator(
						ctx, op->unwrap(), pstOrigin(op), std::move(lhs), std::move(rhs), scope
					));
					lhs = std::move(next_lhs);
				}

				node = makeBox<ChainComparisonExpr>(ctx, pstOrigin(stmt), std::move(comparisons));
			}

			void visitAssignment(pst::Access<pst::expr::Assignment> stmt) override {
				auto op = stmt->getAssignmentType().unlock(ctx)->unwrap();

				auto var = stmt->getVariables();

				auto location_expr_qresult = subExprFromPST(ctx, unlockOrFail(ctx, var));
				if (location_expr_qresult.hasFailed()) return;
				auto location_expr = std::move(location_expr_qresult).valueOrThrow();

				// If left side of the assignment is a ref/box, dereference it first.
				auto location_type = location_expr->expression_type.getValueType();
				if (location_type.getRefKind() != tsh::ReferenceKind::Direct)
					location_expr = makeBox<DerefExpr>(
						ctx, location_expr->origin.generatedFrom(), std::move(location_expr)
					);

				if (not location_expr->expression_type.getValueCategory().isMutable()) {
					ctx.log<dia::PlaceholderError>(
						"Left side of assignment can't be immutable.", stmt->getStablePosition()
					);
					return;
				}

				ctx.log<dia::NotYetImplementedCodeError>(
					base::strConcat(
						"'",
						op.str(),
						"' assignment for type: '",
						location_type.sourceTypeName(ctx),
						"'."
					),
					stmt->getStablePosition()
				);
			}

			void visitArrayLiteral(pst::Access<pst::expr::ArrayLiteral> stmt) override {
				auto                   list_unlocked = stmt->getList().unlock(ctx);
				std::vector<Box<Expr>> elems;
				elems.reserve(list_unlocked->size());
				base::Optional<tsh::ValueType<>> elem_type;

				for (auto elem_holder: *list_unlocked) {
					auto elem_pst_expr = elem_holder.unlock(ctx)->getExpr();
					auto elem          = subExprFromPST(ctx, unlockOrFail(ctx, elem_pst_expr));
					if (elem.hasFailed()) return;

					if (auto curr_elem_type = elem.valueOrThrow()->expression_type.getValueType();
					    elem_type && curr_elem_type != *elem_type) {
						ctx.log<dia::PlaceholderError>(
							base::strConcat(
								"Invalid array element type. Expected `",
								elem_type->sourceTypeName(ctx),
								"`, but got `",
								curr_elem_type.sourceTypeName(ctx),
								"`. All array elements must be of the same type."
							),
							elem_pst_expr.unlock(ctx)->getStablePosition()
						);
						return;
					}

					elems.emplace_back(std::move(elem).valueOrThrow());
					if (!elem_type) elem_type = elems.back()->expression_type.getValueType();
				}

				// Some type had to be chosen. `void` would perhaps make more sense,
				// but it seemed to break some assumptions of the compiler and cause panics.
				// @TODO: #3707 When fixed, think about making this `void`.
				auto elem_type_of_empty_array = tsh::ValueType<>::direct(tsh::getUnitType());

				auto type = ctx.query<tsh::QueryStaticArrayType>(
					{ .element_type = elem_type.copyValueOr(elem_type_of_empty_array),
					  .size         = elems.size() }
				);
				node = makeBox<CreateAggregateExpr>(ctx, pstOrigin(stmt), type, std::move(elems));
			}
		};
	}

	ExprConstructionResult subExprFromPST(
		query::Context& ctx, pst::Access<pst::ExprElement> element
	) {
		PstExprToHoutExprVisitor visitor(ctx);
		element->acceptExprVisitor(visitor);

		if_opt_some(visitor.node, expr) return std::move(expr);
		return query::Failed();
	}
}

namespace compiler::helios {
	struct IMPLEMENT_QUERY(QueryHoutOfExpr, ExprConstructionResult) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			// @TODO static assert this is top-expr
			auto element = key.element.unlockOpt(ctx);
			if (element.empty()) {
				// PST should have reported parsing error for this, so we just return failure here.
				return query::Failed();
			}
			return code::subExprFromPST(ctx, element.value());
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryHoutOfExpr)

	query::QResult<BoxOrCRef<code::Expr>> getHoutOfExprWithExpectedType(
		query::Context&                                  ctx,
		const pst::GenericPSTQueryKey<pst::ExprElement>& pst_expr,
		const tsh::ValueType<>                           expected_type,
		base::Optional<dia::StablePosition>              coercion_expects_pos,
		const coercions::CoercionErrorOverrides&         error_overrides
	) {
		auto expr_hout_qresult = ctx.query<QueryHoutOfExpr>({ pst_expr.element });

		UNPACK_QRESULT_CREF_TO_BOX(CRef<code::Expr> expr_hout =, expr_hout_qresult);

		UNPACK_QRESULT(
			const coercions::Coercion coercion =,
			coercions::validCoercionOf(
				ctx,
				expr_hout,
				expected_type,
				pst_expr.element.unlock(ctx)->getStablePosition(),
				coercion_expects_pos,
				error_overrides
			)
		);
		return coercions::applyCoercionFromRef(ctx, coercion, expr_hout);
	}

	query::QResult<BoxOrCRef<code::Expr>> getHoutOfExprWithExpectedTypes(
		query::Context&                                  ctx,
		const pst::GenericPSTQueryKey<pst::ExprElement>& pst_expr,
		const std::vector<tsh::ValueType<>>&             expected_types
	) {
		CORE_ASSERT(!expected_types.empty(), "At least one expected type has to be provided.");
		if (expected_types.size() == 1)
			return getHoutOfExprWithExpectedType(ctx, pst_expr, expected_types.front());

		auto expr_hout_qresult = ctx.query<QueryHoutOfExpr>({ pst_expr.element });

		UNPACK_QRESULT_CREF_TO_BOX(CRef<code::Expr> expr_hout =, expr_hout_qresult);

		std::vector<tsh::coercions::Coercion> failures;
		failures.reserve(expected_types.size());

		for (const tsh::ValueType<>& expected_type: expected_types) {
			tsh::coercions::Coercion coercion
			    = coercions::coercionOf(ctx, expr_hout, expected_type);
			if (coercion.isValid())
				return coercions::applyCoercionFromRef(ctx, coercion, expr_hout);

			failures.push_back(std::move(coercion));
		}

		coercions::logNoMatchingExpectedTypeFailure(
			ctx, failures, pst_expr.element.unlock(ctx)->getStablePosition()
		);
		return query::Failed();
	}

	query::QResult<Box<code::Expr>> code::subExprFromPSTWithType(
		query::Context&                          ctx,
		pst::Access<pst::ExprElement>            element,
		tsh::ValueType<>                         expected_type,
		base::Optional<dia::StablePosition>      coercion_expects_pos,
		const coercions::CoercionErrorOverrides& error_overrides
	) {
		auto expr_hout_qresult = code::subExprFromPST(ctx, element);
		UNPACK_QRESULT_MOVE(auto expr_hout =, expr_hout_qresult);
		const auto source_position = element->getStablePosition();

		return coercions::coerceFromBox(
			ctx,
			std::move(expr_hout),
			expected_type,
			source_position,
			coercion_expects_pos,
			error_overrides
		);
	}
}
