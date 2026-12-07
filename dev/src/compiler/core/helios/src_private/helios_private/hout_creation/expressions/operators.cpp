// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "operators.hpp"

#include "errors.hpp"
#include "function_calls/call_processing.hpp"

#include <frontend/pst_parser/elements/hierarchy/expressions/assignment.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/lang_primitives.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios/tsh/abstract_type.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/hout_creation/shorthands/shorthands.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/maps.hpp>

#include <lang_definitions/key_spec_op.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <algorithm>
#include <iterator>
#include <tuple>
#include <utility>
#include <vector>

namespace {
	using namespace compiler;
	using namespace compiler::helios;
	using namespace compiler::helios::code;
	using compiler::tsh::coercions::Coercion;

	/**
	 * @brief Tries to find a common type for builtin binary operation arguments through implicit
	 * coercion. If any of the arguments is not a direct type a coercion to the direct type will be
	 * forced.
	 * @return Optional pair of (common_type, {left_coercion, right_coercion}).
	 */
	base::Optional<std::tuple<tsh::ValueType<>, Coercion, Coercion>> findCommonTypeWithCoercion(
		query::Context& ctx, base::CRef<Expr> lhs, base::CRef<Expr> rhs
	) {
		auto lhs_type = lhs->expression_type.getValueType();
		auto rhs_type = rhs->expression_type.getValueType();

		// Numeric operators only work on direct values. When provided with references or box types
		// we have to force a coercion to a direct type which will insert a DerefExpr. This is
		// needed to handle cases like: var x = referenceA + referenceB.
		auto lhs_direct = lhs_type.toDirect();
		auto rhs_direct = rhs_type.toDirect();

		// Try to coerce both values to the rhs direct type.
		Coercion lhs_to_rhs = coercions::coercionOf(ctx, lhs, rhs_direct);
		Coercion rhs_to_rhs = coercions::coercionOf(ctx, rhs, rhs_direct);

		if (lhs_to_rhs.isValid() && rhs_to_rhs.isValid())
			return std::make_tuple(rhs_direct, std::move(lhs_to_rhs), std::move(rhs_to_rhs));

		// Try to coerce both values to the lhs direct type.
		Coercion lhs_to_lhs = coercions::coercionOf(ctx, lhs, lhs_direct);
		Coercion rhs_to_lhs = coercions::coercionOf(ctx, rhs, lhs_direct);

		if (lhs_to_lhs.isValid() && rhs_to_lhs.isValid())
			return std::make_tuple(lhs_direct, std::move(lhs_to_lhs), std::move(rhs_to_lhs));

		// Invalid coercion.
		return {};
	}

	/**
	 * @brief Resolves a builtin binary numeric operator into HELIOS expression. If it cannot be
	 * resolved correctly (for example, because there is no language primitive that matches the @p
	 * lhs and @p rhs types) an error is logged and a query failure is returned.
	 * @note This in not responsible for desugaring assignment operators, for those see @ref
	 * desugarAssignmentOperator instead.
	 * @param ctx Query context
	 * @param op Operator to be resolved
	 * @param lhs Left hand side argument of the operator
	 * @param rhs Right hand side argument of the operator
	 * @return Corresponding desugared expression
	 */
	query::QResult<Box<code::Expr>> desugarBuiltinBinaryOperation(
		query::Context&        ctx,
		BuiltinBinaryOperation operation,
		Box<code::Expr>        lhs,
		Box<code::Expr>        rhs
	) {
		using enum PreDesugarBinaryOperator;
		using namespace compiler::helios::code::shorthands;
		Shorthand s{ ctx };

		auto new_origin = elementOriginOrdered(lhs->origin, rhs->origin);

		if (std::holds_alternative<BuiltinBinary>(operation))
			return withOrigin(
				new_origin,
				s.binOp(std::move(lhs), std::get<BuiltinBinary>(operation), std::move(rhs))
			);

		CORE_ASSERT(
			std::holds_alternative<PreDesugarBinaryOperator>(operation),
			"Operation should be `PreDesugarBinaryOperator` at this point"
		);
		auto op = std::get<PreDesugarBinaryOperator>(operation);

		switch (op) {
		case IntegerPow: {
			if (!isLanguagePrimitivePresent(ctx, LanguagePrimitive::PowInt)) {
				ctx.log<dia::PlaceholderError>(base::strConcat(
					"Calling an operator that requires '",
					base::enumToStr(LanguagePrimitive::PowInt),
					"' language primitive, but no such primitive was found."
				));
				return query::Failed();
			}
			auto callee = bakeLanguagePrimitiveWithTypes(
				ctx, LanguagePrimitive::PowInt, { lhs->expression_type.getValueType() }
			);
			return withOrigin(new_origin, s.call(s.ident(callee), std::move(lhs), std::move(rhs)));
		}
		case FloatPow: {
			auto lang_primitive = [&] -> base::Optional<LanguagePrimitive> {
				auto type = lhs->expression_type.getType();
				if (type == tsh::getFloatType(ctx, 32))
					return LanguagePrimitive::PowF32;
				else if (type == tsh::getFloatType(ctx, 64))
					return LanguagePrimitive::PowF64;
				else
					return {};
			}();
			if_opt_none(lang_primitive) {
				// @TODO: #1498 handle other float types
				ctx.log<dia::NotYetImplementedCodeError>(
					base::strConcat("Float exponentiation on unhandled type. Only `f32` and `f64` "
				                    "are handled for now.")
				);
				return query::Failed();
			}
			if (!isLanguagePrimitivePresent(ctx, lang_primitive.value())) {
				ctx.log<dia::PlaceholderError>(base::strConcat(
					"Calling an operator that requires '",
					base::enumToStr(lang_primitive.value()),
					"' language primitive, but no such primitive was found."
				));
				return query::Failed();
			}
			auto callee = ctx.query<helios::QueryLanguagePrimitiveSymID>({ lang_primitive.value() })
			                  ->valueOrThrow();
			return withOrigin(new_origin, s.call(s.ident(callee), std::move(lhs), std::move(rhs)));
		}
		}
		CORE_UNREACHABLE();
	}

	/**
	 * @brief Filters a list of function symbols based on their operatoriness.
	 * @note This throws when a given symbol cannot be associated with a function declaration.
	 * @param ctx The context of the query
	 * @param function_syms The list of function symbols to filter
	 * @param opiness The operatoriness to filter by
	 */
	void filterFunctionsByOperatoriness(
		query::Context&                              ctx,
		std::vector<SymID>&                          function_syms,
		const HOUTFunctionDeclaration::Operatoriness opiness
	) {
		base::filterVectorInPlace(function_syms, [&](const SymID& sym) {
			return ctx.query<QueryDeclOfFun>(sym)->valueOrThrow().operatoriness == opiness;
		});
	}


	/**
	 * @brief Moves the symbols that are not functions/operators (e.g. variables, fields, templates) out of
	 * @p candidates and returns them.
	 */
	std::vector<SymID> takeNonFunctions(std::vector<SymID>& candidates) {
		return base::takeOutIf(candidates, [](const SymID sym) { return !isFunctionLike(kind(sym)); });
	}

	/**
	 * @brief Fails with diagnostic if @p candidates mix function like and non-function
	 * symbols together.
	 * Used for validating operator candidates found by lookup.
	 
	 * @param op The operator being looked-up
	 * @param op_origin The origin of the operator in the source code
	 * @param candidates The list of candidate symbols for the operator
	 */
	void failOnMixedOperatorCandidates(
		query::Context&           ctx,
		const lexer::Operator&    op,
		const ElementOrigin&      op_origin,
		const std::vector<SymID>& candidates
	) {
		const auto is_function = [](const SymID sym) { return isFunctionLike(kind(sym)); };
		
		if (std::ranges::all_of(candidates, is_function)
		    or std::ranges::none_of(candidates, is_function))
			return;
		
		ctx.log<dia::PlaceholderError>(
			base::strConcat(
				"`",
				op.value.strView(),
				"` names both a function and something that is not a function here, "
				"so it cannot be used as an operator."
			),
			op_origin.getStablePosition()
		);
		query::throwFailed();
	}

	/**
	 * @brief Generates a diagnostic for the case when an operator name
	 * finds some symbols, but none of them are functions-like.
	 * 
	 * @param op The operator being looked-up
	 * @param op_origin The origin of the operator in the source code
	 * @param non_functions The list of looked-up symbols that are not functions
	 */
	void failOnNonFunctionOperator(
		query::Context&           ctx,
		const lexer::Operator&    op,
		const ElementOrigin&      op_origin,
		const std::vector<SymID>& non_functions
	) {
		const auto name        = op.value.strView();
		const auto position    = op_origin.getStablePosition();
		const auto is_template = [](SymID sym) { return kind(sym) == SymbolKind::Template; };
		if (std::ranges::any_of(non_functions, is_template)) {
			// simple heuristic for diagnostic with templates
			ctx.log<dia::PlaceholderError>(
				base::strConcat("`", name, "` is a template, it cannot be an operator yet."),
				position
			);
		} else {
			ctx.log<dia::PlaceholderError>(
				base::strConcat(
					"`",
					name,
					"` is used as an operator here, but it is not an operator. "
					"Is an operator, a `,` or a `;` missing next to it?"
				),
				position
			);
		}
		query::throwFailed();
	}

	/**
	 * @brief Position of the name in the declaration of a function (e.g. `foo` in `fun foo(...)`).
	 */
	dia::StablePosition declaredNamePosition(query::Context& ctx, SymID symbol) {
		const auto element = maybeSymbolPst(symbol);
		CORE_ASSERT(element.has_value(), "An operator candidate should be declared in the source");
		const auto stmt = element->unlock(ctx).dynamicCast<pst::Stmt>();
		CORE_ASSERT(stmt.has_value(), "A function declaration should be a statement");
		const auto identifier = (*stmt)->getDeclSymbolIdentifier();
		CORE_ASSERT(identifier.has_value(), "A function declaration should have a name");
		return identifier->unlock(ctx)->getStablePosition();
	}

	/**
	 * @brief Logs that the identifier operator @p op is used infix, while none of the functions
	 * named by it (@p non_infix_candidates) is declared `infix`. Each of them gets a note.
	 */
	void reportOperatorNotDeclaredInfix(
		query::Context&           ctx,
		const lexer::Operator     op,
		const ElementOrigin&      op_origin,
		const std::vector<SymID>& non_infix_candidates
	) {
		auto error = makeBox<OperatorNotDeclaredInfixError>(
			op_origin.getStablePosition().value(), op.str()
		);
		for (const auto candidate: non_infix_candidates) {
			error->addAttachedMessage(makeBox<OperatorDeclaredWithoutInfixNote>(
				declaredNamePosition(ctx, candidate), op.str()
			));
		}
		ctx.log(std::move(error));
	}
}

namespace compiler::helios::code {
	bool isNumericOperator(const lexer::Operator op) {
		static const std::set<std::string> numeric_ops
			= { "+",  "-",  "*",  "/", "%", "**", "<", "<=", ">",
			    ">=", "==", "!=", "&", "|", "^",  "~", "<<", ">>" };
		return numeric_ops.contains(op.str());
	}

	base::Optional<std::tuple<BuiltinUnary, tsh::coercions::Coercion>> findNumericUnaryBuiltin(
		query::Context& ctx, lexer::Operator op, const CRef<Expr> expr
	) {
		auto                     operation_kind = expr->expression_type.getType().getKind();
		auto                     direct_type    = expr->expression_type.getValueType().toDirect();
		tsh::coercions::Coercion coercion       = coercions::coercionOf(ctx, expr, direct_type);
		if (not coercion.isValid()) return {};

		const static base::Map<std::pair<lexer::Operator, tsh::Kind>, BuiltinUnary> numeric_operators
			= {
				  /// Negations ///
				  { { base::StrID("-"), tsh::Kind::Integral }, BuiltinUnary::IntegerNegation },
				  { { base::StrID("-"), tsh::Kind::Float }, BuiltinUnary::FloatNegation },

				  /// Bitwise negation ///
				  { { base::StrID("~"), tsh::Kind::Integral }, BuiltinUnary::IntegerBitNot },
			  };

		if (numeric_operators.contains({ op, operation_kind }))
			return std::make_tuple(numeric_operators.at({ op, operation_kind }), coercion);

		return {};
	}

	base::Optional<
		std::tuple<BuiltinBinaryOperation, tsh::coercions::Coercion, tsh::coercions::Coercion>>
		findNumericBinaryBuiltin(
			query::Context& ctx, lexer::Operator op, CRef<Expr> lhs, CRef<Expr> rhs
		) {
		auto common_type_res = findCommonTypeWithCoercion(ctx, lhs, rhs);
		if (!common_type_res.has_value()) return {};

		auto& [common_type, lhs_coercion, rhs_coercion] = common_type_res.value();

		auto operation_kind = common_type.getType().getKind();

		const static base::Map<std::pair<lexer::Operator, tsh::Kind>, BuiltinBinaryOperation>
			numeric_operators = {
				/// Integer arithmetic ///
				{ { base::StrID("+"), tsh::Kind::Integral }, BuiltinBinary::IntegerAdd },
				{ { base::StrID("-"), tsh::Kind::Integral }, BuiltinBinary::IntegerSub },
				{ { base::StrID("*"), tsh::Kind::Integral }, BuiltinBinary::IntegerMul },
				{ { base::StrID("/"), tsh::Kind::Integral }, BuiltinBinary::IntegerDiv },
				{ { base::StrID("%"), tsh::Kind::Integral }, BuiltinBinary::IntegerMod },
				{ { base::StrID("**"), tsh::Kind::Integral }, PreDesugarBinaryOperator::IntegerPow },

				/// Bitwise operations ///
				{ { base::StrID("&"), tsh::Kind::Integral }, BuiltinBinary::IntegerBitAnd },
				{ { base::StrID("|"), tsh::Kind::Integral }, BuiltinBinary::IntegerBitOr },
				{ { base::StrID("^"), tsh::Kind::Integral }, BuiltinBinary::IntegerBitXor },
				{ { base::StrID("<<"), tsh::Kind::Integral }, BuiltinBinary::IntegerShl },
				{ { base::StrID(">>"), tsh::Kind::Integral }, BuiltinBinary::IntegerShr },

				/// Integer comparisons ///
				{ { base::StrID("<"), tsh::Kind::Integral }, BuiltinBinary::IntegerLt },
				{ { base::StrID(">"), tsh::Kind::Integral }, BuiltinBinary::IntegerGt },
				{ { base::StrID("<="), tsh::Kind::Integral }, BuiltinBinary::IntegerLteq },
				{ { base::StrID(">="), tsh::Kind::Integral }, BuiltinBinary::IntegerGteq },
				{ { base::StrID("=="), tsh::Kind::Integral }, BuiltinBinary::IntegerEq },
				{ { base::StrID("!="), tsh::Kind::Integral }, BuiltinBinary::IntegerNeq },

				/// Floating point arithmetic ///
				{ { base::StrID("+"), tsh::Kind::Float }, BuiltinBinary::FloatAdd },
				{ { base::StrID("-"), tsh::Kind::Float }, BuiltinBinary::FloatSub },
				{ { base::StrID("*"), tsh::Kind::Float }, BuiltinBinary::FloatMul },
				{ { base::StrID("/"), tsh::Kind::Float }, BuiltinBinary::FloatDiv },
				{ { base::StrID("%"), tsh::Kind::Float }, BuiltinBinary::FloatMod },
				{ { base::StrID("**"), tsh::Kind::Float }, PreDesugarBinaryOperator::FloatPow },

				/// Floating point comparisons ///
				{ { base::StrID("<"), tsh::Kind::Float }, BuiltinBinary::FloatLt },
				{ { base::StrID(">"), tsh::Kind::Float }, BuiltinBinary::FloatGt },
				{ { base::StrID("<="), tsh::Kind::Float }, BuiltinBinary::FloatLteq },
				{ { base::StrID(">="), tsh::Kind::Float }, BuiltinBinary::FloatGteq },
				{ { base::StrID("=="), tsh::Kind::Float }, BuiltinBinary::FloatEq },
				{ { base::StrID("!="), tsh::Kind::Float }, BuiltinBinary::FloatNeq },
			};

		if (numeric_operators.contains({ op, operation_kind }))
			return std::make_tuple(
				numeric_operators.at({ op, operation_kind }),
				std::move(lhs_coercion),
				std::move(rhs_coercion)
			);

		return {};
	}


	/**
	 * Validates the set of binary operator candidates.
	 * Reports diagnostic and throws query::Failed if the candidate set is invalid.
	 */
	void validateBinaryOperatorCandidateSet(
		query::Context& ctx,
		lexer::Operator op,
		ElementOrigin op_origin,
		const std::vector<SymID>& all_candidates,
		const std::vector<SymID>& all_infix_candidates,
		const std::vector<SymID>& all_method_candidates,
		const std::vector<SymID>& method_infix_candidates,

	) {
		// PR: deal with this function properly, it does not compile

		// An identifier operator (`a foo b`) only considers functions declared `infix`.
		// If there are none, but there are functions of that name, the modifier is likely missing.
		if (infix_candidates.empty() && lexer::isIdentifierString(op.value.strView())
		    && !non_infix_candidates.empty()) {
			reportOperatorNotDeclaredInfix(ctx, op, op_origin, non_infix_candidates);
			query::throwFailed();
		}
		if (infix_candidates.empty())
			failOnNonFunctionOperator(ctx, op, op_origin, non_function_candidates);

		failOnMixedOperatorCandidates(ctx, op, op_origin, infix_candidates);


	}

	Box<Expr> resolveBinaryOperator(
		query::Context& ctx,
		lexer::Operator op,
		ElementOrigin   op_origin,
		Box<Expr>       lhs,
		Box<Expr>       rhs,
		ScopeID         scope
	) {
		//@TODO: #3702 handle custom, or otherwise fancy operators ending with `=`
		CORE_ASSERT(!op.isAssignment(), "Assignement operator should be desugared by now.");

		const auto lhs_type = lhs->expression_type.getValueType();
		const auto rhs_type = rhs->expression_type.getValueType();

		// Binary operator resolution now happens in two steps:
		// 1. If the arguments are both numeric (integral or float) and the operator is a
		// built-in arithmetic operator, we look for promotions from left to right and from
		// right to left, and then use the built-in operator on the promoted-to type.
		// 2. Otherwise, we perform "regular" lookup. This includes lookups in two places:
		//    a. The calling scope (a user can define a standalone function named `+`).
		//    b. The type of the left-hand side argument (for an operator method).
		// Next, we perform typical overload resolution.

		// Step 1. — special path for numeric promotions
		// @TODO: #3700 It always prefers builtin numeric to user-defined operator
		if (lhs_type.getType().isNumeric() && rhs_type.getType().isNumeric()
		    && isNumericOperator(op)) {
			auto numeric_builtin_opt = findNumericBinaryBuiltin(ctx, op, lhs.ref(), rhs.ref());

			if_opt_some(numeric_builtin_opt, numeric_builtin) {
				using namespace compiler::helios::code::shorthands;
				Shorthand s{ ctx };

				auto [operation, lhs_coercion, rhs_coercion] = numeric_builtin;

				// The backends cannot lower a floating-point remainder yet.
				if (operation == BuiltinBinaryOperation{ BuiltinBinary::FloatMod }) {
					ctx.log<dia::PlaceholderError>(
						"Operator `%` is not supported for floating-point types yet.",
						op_origin.getStablePosition()
					);
					query::throwFailed();
				}

				auto coerced_lhs = coercions::applyCoercion(ctx, lhs_coercion, std::move(lhs));
				auto coerced_rhs = coercions::applyCoercion(ctx, rhs_coercion, std::move(rhs));

				return desugarBuiltinBinaryOperation(
						   ctx, operation, std::move(coerced_lhs), std::move(coerced_rhs)
				)
				    .valueOrThrow();
			}
		}

		// Step 2. — Regular lookup and overload resolution
		const auto lookup_result  = HInterface::ofScopeWithParents(scope).lookup(ctx, op.value);
		
		auto       all_candidates = lookup_result->valueOrThrow().leaves();
		std::vector<SymID> all_method_candidates;
		
		// Append builtin operator symbols to the list of all candidates.
		for (const auto [builtin_operator_sym, _]:
		     *ctx.query<QueryRegularBuiltinOperatorSymbols>({})) {
			if (name(builtin_operator_sym) == op.value)
				all_candidates.push_back(builtin_operator_sym);
		}
	

		// Step 2b. — Look for operator methods declared on the left-hand side's type
		// (classes and tuples only)
		const auto lhs_abstract_type = lhs_type.getType();
		if (lhs_abstract_type.getKind() == tsh::Kind::Class
		    || lhs_abstract_type.getKind() == tsh::Kind::Tuple) {
			
			const auto method_lookup_result
				= HInterface::ofTypeInstance(lhs_abstract_type).lookup(ctx, op.value);
			all_method_candidates = method_lookup_result->valueOrThrow().leaves();
			
			// A method can also be found by the scope lookup above, e.g. inside its own class.
			// It needs deduplicating so that it doesn't appear twice in diagnostics.
			auto method_candidates_new = all_method_candidates;
			base::filterVectorInPlace(method_candidates_new, [&](SymID sym) {
				return not std::ranges::contains(all_candidates, sym);
			});

			base::appendToVector(all_candidates, method_candidates_new);
		}


		// now we filter all_candidates to only include infix functions
		auto non_infix_candidates = base::takeOutIf(all_candidates, [&](SymID sym) {
			return ctx.query<QueryDeclOfFun>(sym)->valueOrThrow().operatoriness != HOUTFunctionDeclaration::Operatoriness::Infix;
		});

		std::vector<SymID> infix_candidates = std::move(all_candidates);

		auto method_infix_candidates = all_method_candidates;
		base::filterVectorInPlace(method_infix_candidates, [&](SymID sym) {
			return ctx.query<QueryDeclOfFun>(sym)->valueOrThrow().operatoriness == HOUTFunctionDeclaration::Operatoriness::Infix;
		});

		validateBinaryOperatorCandidateSet(
			ctx,
			op,
			op_origin,
			all_candidates,
			all_method_candidates,
			infix_candidates,
			method_infix_candidates
		);

		return processBinaryOperatorCall(
				   ctx, infix_candidates, method_infix_candidates, std::move(lhs), std::move(rhs), op_origin
		)
		    .valueOrThrow();
	}

	Box<Expr> resolveUnaryOperator(
		query::Context&                              ctx,
		lexer::Operator                              op,
		ElementOrigin                                op_origin,
		Box<Expr>                                    inner,
		const ScopeID                                scope,
		const HOUTFunctionDeclaration::Operatoriness operatoriness
	) {
		CORE_ASSERT(
			operatoriness == HOUTFunctionDeclaration::Operatoriness::Prefix
				|| operatoriness == HOUTFunctionDeclaration::Operatoriness::Suffix,
			"resolveUnaryOperator should only filter for prefix or suffix operators"
		);
		// Unary operator resolution happens in two steps:
		// 1. If the argument is numeric (integral or float) and the operator is a built-in
		//    numeric operator, we perform any needed coercion and emit a UnaryOperatorExpr.
		// 2. Otherwise, we perform "regular" lookup. This includes lookups in two places:
		//    a. The calling scope (a user can define a standalone function named `+`).
		//    b. The type of the only argument (for an operator method).
		// Next, we perform typical overload resolution.

		// Step 1. — special path for numeric promotions
		if (operatoriness == HOUTFunctionDeclaration::Operatoriness::Prefix
		    && inner->expression_type.getType().isNumeric() && isNumericOperator(op)) {
			auto numeric_builtin_opt = findNumericUnaryBuiltin(ctx, op, inner.ref());
			auto new_origin          = elementOriginOrdered(op_origin, inner->origin);

			if_opt_some(numeric_builtin_opt, numeric_builtin) {
				auto [operation, coercion] = numeric_builtin;
				auto coerced_inner = coercions::applyCoercion(ctx, coercion, std::move(inner));
				return makeBox<UnaryOperatorExpr>(
					ctx, new_origin, operation, std::move(coerced_inner)
				);
			}
		}

		// Step 2. — Regular lookup and overload resolution
		const auto lookup_result  = HInterface::ofScopeWithParents(scope).lookup(ctx, op.value);
		auto       all_candidates = lookup_result->valueOrThrow().leaves();
		std::vector<SymID> method_candidates;
		for (const auto [builtin_operator_sym, _]:
		     *ctx.query<QueryRegularBuiltinOperatorSymbols>({})) {
			if (name(builtin_operator_sym) == op.value)
				all_candidates.push_back(builtin_operator_sym);
		}
		failOnMixedOperatorCandidates(ctx, op, op_origin, all_candidates);
		// Kept only to explain why no operator was found (e.g. `MOD` in `res MOD` is a variable).
		std::vector<SymID> non_function_candidates = takeNonFunctions(all_candidates);
		filterFunctionsByOperatoriness(ctx, all_candidates, operatoriness);

		// Step 2b. — Look for operator methods declared on the operand's own type (classes only)
		const auto inner_type = inner->expression_type.getType();
		if (inner_type.getKind() == tsh::Kind::Class) {
			const auto method_lookup_result
				= HInterface::ofTypeInstance(inner_type).lookup(ctx, op.value);
			method_candidates = method_lookup_result->valueOrThrow().leaves();
			std::ranges::copy(
				takeNonFunctions(method_candidates), std::back_inserter(non_function_candidates)
			);
			filterFunctionsByOperatoriness(ctx, method_candidates, operatoriness);

			for (const auto method_candidate: method_candidates)
				if (not std::ranges::contains(all_candidates, method_candidate))
					all_candidates.push_back(method_candidate);
		}
		if (all_candidates.empty())
			failOnNonFunctionOperator(ctx, op, op_origin, non_function_candidates);

		return processUnaryOperatorCall(
				   ctx, all_candidates, method_candidates, std::move(inner), op_origin, operatoriness
		)
		    .valueOrThrow();
	}

	AssignmentStmt desugarAssignmentOperator(
		query::Context& ctx, pst::Access<pst::expr::Assignment> assignment
	) {
		using namespace compiler::helios::code::shorthands;
		Shorthand s{ ctx };

		auto op_wrapped = assignment->getAssignmentType().unlock(ctx);
		auto op         = op_wrapped->unwrap();

		auto var = assignment->getVariables();
		auto val = assignment->getValue();

		CORE_ASSERT(
			op.isAssignment(), "Assignement operator should be present in assignement statement."
		);
		CORE_ASSERT(op.value.strView().back() == '=', "Assignement operatos should end with `=`.");

		auto stripped_op
			= lexer::Operator(base::StrID(op.value.str().substr(0, op.value.size() - 1)));

		Box<code::Expr> location = ctx.query<QueryHoutOfExpr>({ var })->valueOrThrow()->clone();

		auto location_wrapped = s.reusable(s.refOf(std::move(location)));
		auto op_lhs           = s.deref(location_wrapped->nextUse());
		auto location_deref   = s.deref(std::move(location_wrapped));
		auto op_rhs           = ctx.query<QueryHoutOfExpr>({ val })->valueOrThrow()->clone();

		// @TODO: #3697 Improve dia, resolveBinaryOperator throws without knowledge of the
		// original assignment operator, it only knows about the stripped version.
		auto value = code::resolveBinaryOperator(
			ctx,
			stripped_op,
			pstOrigin(op_wrapped),
			std::move(op_lhs),
			std::move(op_rhs),
			ctx.query<QueryPrimaryCodeScopeFor>({ assignment })
		);
		// @TODO: #3697 Improve dia. Coercions happen in places that are not very clear in compact
		// `location X= value` form, for dia purposes add message with extended form as needed.
		auto coerced_value = coercions::coerceFromBox(
								 ctx,
								 std::move(value),
								 location_deref->expression_type.getValueType(),
								 assignment->getStablePosition()
		)
		                         .valueOrThrow();

		return { pstOrigin(assignment), std::move(location_deref), std::move(coerced_value) };
	}

	struct IMPLEMENT_QUERY(QueryRegularBuiltinOperatorSymbols, RegularBuiltinOperatorSymbolMap) {
		static auto provide(Context& ctx, QKey) -> PResult {
			// Preamble
			const auto bool_t = tsh::ValueType<>::direct(tsh::getBoolType());
			using enum HOUTFunctionDeclaration::Operatoriness;
			using enum BuiltinUnary;
			using enum BuiltinBinary;
			using Keyword = lang_def::Keyword;

			// The result map and a helper functions to populate it.
			auto result_ops = RegularBuiltinOperatorSymbolMap{};
			// - Helper function to register a builtin operation that results in a BuiltinBinary.
			const auto builtin_op = [&ctx, &result_ops](
										const base::StrID                               name,
										std::vector<tsh::ValueType<>>                   param_types,
										const tsh::ValueType<>                          return_type,
										const std::variant<BuiltinUnary, BuiltinBinary> bop,
										const HOUTFunctionDeclaration::Operatoriness operatoriness
									) -> void {
				auto builtin = RegularBuiltinOperator{
					.symbol = ctx.query<defgen::QueryGeneratedSymbol>({
						.name = name,
						.generated_symbol_data
						= defgen::BuiltinOperator{
							.operator_type=ctx.query<tsh::QueryFunctionType>({
								.parameter_types = std::move(param_types),
								.result_type     = return_type,
							}),
							.operatoriness=operatoriness,
						},
					}),
					.op     = [&]() -> RegularBuiltinOperator::HOUTRepresentation {
						if (v_matches(bop, BuiltinUnary)) return std::get<BuiltinUnary>(bop);
						if (v_matches(bop, BuiltinBinary)) return std::get<BuiltinBinary>(bop);
						CORE_UNREACHABLE();
					}()
				};
				result_ops.put(builtin.symbol, builtin);
			};

			/// Boolean operations ///
			builtin_op(keywordToStr(lang_def::Keyword::Not), { bool_t }, bool_t, BooleanNot, Prefix);

			/// Meta constructions ///
			const auto meta_t = tsh::ValueType<>::direct(tsh::getMetaType());

			// Immutable view constructors.
			builtin_op(keywordToStr(Keyword::Ref), { meta_t }, meta_t, Ref, Prefix);
			builtin_op(keywordToStr(Keyword::Box), { meta_t }, meta_t, Box, Prefix);
			builtin_op(keywordToStr(Keyword::Ptr), { meta_t }, meta_t, Ptr, Prefix);
			builtin_op(keywordToStr(Keyword::ManyPtr), { meta_t }, meta_t, ManyPtr, Prefix);
			builtin_op(keywordToStr(Keyword::CPtr), { meta_t }, meta_t, CPtr, Prefix);
			builtin_op(keywordToStr(Keyword::Slice), { meta_t }, meta_t, Slice, Prefix);

			// Mutable view constructors.
			const auto writable_view = [&](const Keyword view, const BuiltinUnary op) {
				builtin_op(
					lang_def::writableViewOperator(view).value(), { meta_t }, meta_t, op, Prefix
				);
			};
			writable_view(Keyword::Ref, RefMut);
			writable_view(Keyword::Ptr, PtrMut);
			writable_view(Keyword::ManyPtr, ManyPtrMut);
			writable_view(Keyword::CPtr, CPtrMut);
			writable_view(Keyword::Slice, SliceMut);

			/// Meta comparisons ///
			builtin_op(base::StrID("=="), { meta_t, meta_t }, bool_t, MetaEq, Infix);
			builtin_op(base::StrID("!="), { meta_t, meta_t }, bool_t, MetaNeq, Infix);

			/// Boolean operations ///
			const auto kw_and = keywordToStr(Keyword::And);
			const auto kw_or  = keywordToStr(Keyword::Or);
			builtin_op(kw_and, { bool_t, bool_t }, bool_t, BooleanAnd, Infix);
			builtin_op(kw_or, { bool_t, bool_t }, bool_t, BooleanOr, Infix);
			builtin_op(base::StrID("=="), { bool_t, bool_t }, bool_t, IntegerEq, Infix);
			builtin_op(base::StrID("!="), { bool_t, bool_t }, bool_t, IntegerNeq, Infix);

			/// Character arithmetic ///
			const auto u8_t = tsh::ValueType<>::direct(
				tsh::getIntegralType(ctx, 8, tsh::IntegralAbstractType::Signedness::Unsigned)
			);
			const auto char_t = tsh::ValueType<>::direct(tsh::getCharType());
			builtin_op(base::StrID("<"), { char_t, char_t }, bool_t, IntegerLt, Infix);
			builtin_op(base::StrID("<="), { char_t, char_t }, bool_t, IntegerLteq, Infix);
			builtin_op(base::StrID(">"), { char_t, char_t }, bool_t, IntegerGt, Infix);
			builtin_op(base::StrID(">="), { char_t, char_t }, bool_t, IntegerGteq, Infix);
			builtin_op(base::StrID("=="), { char_t, char_t }, bool_t, IntegerEq, Infix);
			builtin_op(base::StrID("!="), { char_t, char_t }, bool_t, IntegerNeq, Infix);
			builtin_op(base::StrID("-"), { char_t, char_t }, u8_t, IntegerSub, Infix);
			builtin_op(base::StrID("+"), { u8_t, char_t }, char_t, IntegerAdd, Infix);
			builtin_op(base::StrID("+"), { char_t, u8_t }, char_t, IntegerAdd, Infix);

			// Return
			return result_ops;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryRegularBuiltinOperatorSymbols)
}
