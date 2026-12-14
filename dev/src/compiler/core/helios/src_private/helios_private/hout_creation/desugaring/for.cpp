// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "for.hpp"
// @TODO: #2095 Remove with the mock `for` over `List` and `TemporaryRange`.
#include "for_mock.hpp"

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/expr_holders.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_any_statement.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/hout/elements/stmt.hpp>
#include <helios/hout/origin.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/kind.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/value_category.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/hout_creation/definition_generation/length_methods.hpp>
#include <helios_private/hout_creation/expressions/coercions/coercions.hpp>
#include <helios_private/hout_creation/expressions/coercions/errors.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/optional.hpp>

#include <query_framework/context/context.hpp>
#include <string_id/string_id.hpp>

namespace compiler::helios::desugaring {
	namespace {
		struct ForDesugarCtx {
			query::Context&       ctx;
			pst::Access<pst::For> stmt;

			code::ElementOrigin loop_origin;
			code::ElementOrigin iterable_origin;
			code::ElementOrigin iterator_origin;

			// Iterable info.
			tsh::ValueType<> iterable_type;
			bool             collection_is_l_value;
			Box<code::Expr>  iterable_hout;

			// @TODO: #2095 Remove with the mock `for` over `List` and `TemporaryRange`.
			base::Optional<for_mock::MockIterableInfo> mock_iterable;
		};

		tsh::ValueType<> getI64(query::Context& ctx) {
			return tsh::ValueType<>::direct(
				tsh::getIntegralType(ctx, 64, tsh::IntegralAbstractType::Signedness::Signed)
			);
		}

		base::Optional<ForDesugarCtx> buildForDesugarCtx(
			query::Context& ctx, pst::Access<pst::For> stmt
		) {
			// Get the iterable and it's type.
			auto iteration         = stmt->getIteration().unlock(ctx);
			auto iterable_pst      = iteration->getIterable().unlock(ctx);
			auto iterable_hout_res = ctx.query<QueryHoutOfExpr>({ iterable_pst->getExpr() });
			if (iterable_hout_res->hasFailed()) return {};

			Box<code::Expr>  iterable_hout = iterable_hout_res->valueOrThrow()->clone();
			tsh::ValueType<> iterable_type = iterable_hout->expression_type.getValueType();
			tsh::Kind        kind          = iterable_type.getType().getKind();
			bool             iterable_is_r_value
				= not iterable_hout->expression_type.getValueCategory().canBeAssignedTo();

			// @TODO: #2095 Remove with the mock `for` over `List` and `TemporaryRange`.
			auto mock_iterable = for_mock::getMockIterableInfo(ctx, iterable_type);

			if (kind != tsh::Kind::StaticArray and not mock_iterable.has_value()) {
				ctx.log<dia::NotYetImplementedCodeError>(
					base::strConcat(
						"`for` statements for non-array type: ", iterable_type.sourceTypeName(ctx)
					),
					code::pstOrigin(iterable_pst).getSourcePosition(ctx)
				);
				return {};
			}

			return ForDesugarCtx{
				.ctx             = ctx,
				.stmt            = stmt,
				.loop_origin     = code::pstOrigin(stmt),
				.iterable_origin = code::pstOrigin(iterable_pst),
				.iterator_origin = code::pstOrigin(iteration->getIteratorIdentifier().unlock(ctx)),
				.iterable_type   = iterable_type,
				.collection_is_l_value = not iterable_is_r_value,
				.iterable_hout         = std::move(iterable_hout),
				.mock_iterable         = mock_iterable,
			};
		}

		/**
		 * @brief The per-kind pieces of a desugared `for`: the first index, the length and the
		 * element at `__index` (before it is coerced to the iterator type).
		 */
		struct LoopParts final {
			Box<code::Expr> index_start;
			Box<code::Expr> length;
			Box<code::Expr> raw_element;
		};

		// var __idx: i64 = <index_start>
		Box<code::Stmt> buildIndexVar(
			const ForDesugarCtx& ctx, SymID idx_sym, Box<code::Expr> index_start
		) {
			return makeBox<code::VariableStmt>(
				code::generatedOrigin(), std::move(index_start), getI64(ctx.ctx), idx_sym
			);
		}

		// Length is calculated once before the loop.
		// let __len: i64 = <length>
		Box<code::Stmt> buildLengthVar(
			const ForDesugarCtx& ctx, SymID len_sym, Box<code::Expr> length
		) {
			return makeBox<code::VariableStmt>(
				code::generatedOrigin(), std::move(length), getI64(ctx.ctx), len_sym
			);
		}

		// __idx = 0; __len = <len __collection> / <constant>; element = __collection[__idx]
		LoopParts buildStaticArrayParts(
			const ForDesugarCtx& ctx,
			Box<code::Expr>      iterable_reusable_opt,
			Box<code::Expr>      collection_next_use,
			SymID                idx_sym
		) {
			const auto gen = code::generatedOrigin();

			SymID length_method_sym
				= defgen::lengthMethodForType(ctx.ctx, ctx.iterable_type.getType());

			Box<code::Expr> length_arg = std::move(iterable_reusable_opt);
			if (not ctx.collection_is_l_value)
				length_arg = makeBox<code::RefOfExpr>(ctx.ctx, gen, std::move(length_arg));

			std::vector<Box<code::Expr>> length_args;
			length_args.emplace_back(std::move(length_arg));

			Box<code::Expr> len_expr = makeBox<code::CallExpr>(
				ctx.ctx,
				code::generatedOrigin(),
				makeBox<code::IdentifierExpr>(ctx.ctx, code::generatedOrigin(), length_method_sym),
				std::move(length_args)
			);

			// If the iterable is not direct, we dereference it first.
			Box<code::Expr> base_expr = [&]() -> Box<code::Expr> {
				bool needs_deref = ctx.iterable_type.getRefKind() != tsh::ReferenceKind::Direct
				                || ctx.collection_is_l_value;
				if (needs_deref)
					return makeBox<code::DerefExpr>(ctx.ctx, gen, std::move(collection_next_use));
				return std::move(collection_next_use);
			}();

			auto zero = makeBox<code::DefaultValueExpr>(ctx.ctx, gen, getI64(ctx.ctx).getType());
			return LoopParts{
				.index_start = std::move(zero),
				.length      = std::move(len_expr),
				.raw_element = makeBox<code::IndexExpr>(
					ctx.ctx,
					gen,
					std::move(base_expr),
					makeBox<code::IdentifierExpr>(ctx.ctx, gen, idx_sym)
				),
			};
		}

		// @TODO: #2095 Remove with the mock `for` over `List` and `TemporaryRange`.
		base::Optional<LoopParts> buildMockParts(
			ForDesugarCtx&  ctx,
			Box<code::Expr> iterable_reusable,
			Box<code::Expr> collection_next_use,
			SymID           idx_sym
		) {
			auto parts = for_mock::buildMockLoopParts(
				{
					.ctx                   = ctx.ctx,
					.info                  = ctx.mock_iterable.value(),
					.iterable_type         = ctx.iterable_type,
					.collection_is_l_value = ctx.collection_is_l_value,
					.iterable_origin       = ctx.iterable_origin,
					.iterable_reusable     = std::move(iterable_reusable),
					.collection_next_use   = std::move(collection_next_use),
					.index_sym             = idx_sym,
				}
			);
			if_opt_none(parts) return {};
			return LoopParts{
				.index_start = std::move(parts->index_start),
				.length      = std::move(parts->length),
				.raw_element = std::move(parts->raw_element),
			};
		}

		// __idx < __len
		Box<code::Expr> buildCondition(const ForDesugarCtx& ctx, SymID idx_sym, SymID len_sym) {
			const auto gen = code::generatedOrigin();
			return makeBox<code::BinaryOperatorExpr>(
				ctx.ctx,
				gen,
				code::BuiltinBinary::IntegerLt,
				makeBox<code::IdentifierExpr>(ctx.ctx, gen, idx_sym),
				makeBox<code::IdentifierExpr>(ctx.ctx, gen, len_sym)
			);
		}

		// let <iter> = <raw_element>;
		// <body>;
		base::Optional<code::CodeBlock> buildWhileBody(
			const ForDesugarCtx& ctx,
			Box<code::Expr>      raw_element,
			SymID                iter_sym,
			tsh::ValueType<>     iter_type,
			const BodyProcessor& process_body
		) {
			auto iter_pst_pos = ctx.stmt->getIteration()
			                        .unlock(ctx.ctx)
			                        ->getIterable()
			                        .unlock(ctx.ctx)
			                        ->getStablePosition();
			auto element_sym_type = raw_element->expression_type.getValueType();
			auto element_expr     = coercions::coerceFromBox(
                ctx.ctx,
                std::move(raw_element),
                iter_type,
                iter_pst_pos,
                {},
                coercions::CoercionErrorOverrides{
						.incompatible_types = [&] -> Box<dia::MessageBase> {
                        return makeBox<dia::PlaceholderError>(
                            base::strConcat(
                                "Cannot coerce collection element type '",
                                element_sym_type.sourceTypeName(ctx.ctx),
                                "' to iterator type '",
                                iter_type.sourceTypeName(ctx.ctx),
                                "'."
                            ),
                            iter_pst_pos
                        );
                    },
                }
            );
			if (element_expr.hasFailed()) return {};

			code::CodeBlock body{};

			// let <user_var> = <raw_element>;
			body.statements.emplace_back(makeBox<code::VariableStmt>(
				ctx.iterator_origin, std::move(element_expr.valueOrPanic()), iter_type, iter_sym
			));

			// <body>;
			auto user_body = process_body(ctx.stmt->getBody());
			for (auto& s: user_body.statements) body.statements.emplace_back(std::move(s));

			return body;
		}

		// __idx = __idx + 1; this runs after the body and on continue.
		Box<code::Stmt> buildForStep(const ForDesugarCtx& ctx, SymID idx_sym) {
			const auto gen = code::generatedOrigin();
			auto idx_ref   = [&] { return makeBox<code::IdentifierExpr>(ctx.ctx, gen, idx_sym); };

			auto one = makeBox<code::LiteralNumericExpr>(
				ctx.ctx,
				gen,
				compiler::numeric_value::NumericValue::createOfType<i64>(
					getI64(ctx.ctx).getType(), 1
				)
					.value()
			);
			return makeBox<code::AssignmentStmt>(
				gen,
				idx_ref(),
				makeBox<code::BinaryOperatorExpr>(
					ctx.ctx, gen, code::BuiltinBinary::IntegerAdd, idx_ref(), std::move(one)
				)
			);
		}
	}

	ForGeneratedSymbols getForGeneratedSymbols(query::Context& ctx, pst::Access<pst::For> stmt) {
		ScopeID for_scope = ctx.query<QueryPrimaryCodeScopeFor>({ stmt });

		auto get_generated_local = [&](base::StrID role, tsh::SymbolType type) {
			// No discriminator in the name: it is part of the query key, so anything derived from
			// the loop (scope id, position, hash) would differ per compilation or move on edits.
			auto name = role;

			// @TODO: #2799 Reconsider the generated symbols scope.
			return ctx.query<defgen::QueryGeneratedSymbol>({
				.name = name,
				.generated_symbol_data
				= defgen::ControlFlowLocal{
					.owning_scope = for_scope,
					.role         = role,
					.type         = type,
				},
			});
		};

		return {
			.iterator = ctx.query<QuerySymbolFromPST>({ stmt->getIteration() }).valueOrThrow(),
			.index = get_generated_local(base::StrID("__index"), tsh::SymbolType::var(getI64(ctx))),
			.length = get_generated_local(base::StrID("__len"), tsh::SymbolType::let(getI64(ctx))),
		};
	}

	base::Optional<code::BlockStmt> desugarFor(
		query::Context&       ctx,
		pst::Access<pst::For> stmt,
		base::Optional<SymID> control_flow_id,
		const BodyProcessor&  process_body
	) {
		auto gen     = code::generatedOrigin();
		auto ctx_opt = buildForDesugarCtx(ctx, stmt);
		if (!ctx_opt.has_value()) return {};
		auto& for_ctx = ctx_opt.value();

		// Get the needed symbols.
		ForGeneratedSymbols symbols = getForGeneratedSymbols(ctx, stmt);
		tsh::ValueType<>    iter_type
			= ctx.query<QueryTypeOfSymbol>(symbols.iterator)->valueOrThrow().getValueType();

		Box<code::Expr> reusable_inner = [&]() -> Box<code::Expr> {
			if (for_ctx.collection_is_l_value)
				return makeBox<code::RefOfExpr>(ctx, gen, std::move(for_ctx.iterable_hout));
			return std::move(for_ctx.iterable_hout);
		}();


		auto iterable_reusable = makeBox<code::ReusableExpr>(ctx, std::move(reusable_inner), true);
		auto iterable_next_use = iterable_reusable->nextUse();

		// @TODO: #2095 Remove the mock branch with the mock `for` over `List` and `TemporaryRange`.
		base::Optional<LoopParts> loop_parts;
		if (for_ctx.mock_iterable.has_value())
			loop_parts = buildMockParts(
				for_ctx, std::move(iterable_reusable), std::move(iterable_next_use), symbols.index
			);
		else
			loop_parts = buildStaticArrayParts(
				for_ctx, std::move(iterable_reusable), std::move(iterable_next_use), symbols.index
			);
		if (!loop_parts.has_value()) return {};

		auto while_body = buildWhileBody(
			for_ctx, std::move(loop_parts->raw_element), symbols.iterator, iter_type, process_body
		);
		if (!while_body.has_value()) return {};

		// Desugar the loop.
		// var __index : i64 = <index_start>;
		// let __len: i64 = <length>;
		// while(__idx < __len) {
		// 		let <iter> = <raw_element>;
		// 		<body>;
		// 		__idx = __idx + 1;
		// }
		code::CodeBlock outer{};
		outer.statements.emplace_back(
			buildIndexVar(for_ctx, symbols.index, std::move(loop_parts->index_start))
		);
		outer.statements.emplace_back(
			buildLengthVar(for_ctx, symbols.length, std::move(loop_parts->length))
		);


		outer.statements.emplace_back(makeBox<code::WhileStmt>(
			for_ctx.loop_origin,
			buildCondition(for_ctx, symbols.index, symbols.length),
			std::move(while_body.value()),
			control_flow_id,
			code::ControlFlowKind::For,
			buildForStep(for_ctx, symbols.index)
		));

		// Emit it in a block so variable names don't collide if two fors are in the same
		// function and for the collection scope to be not accessible from outside the for loop.
		return code::BlockStmt(for_ctx.loop_origin, std::move(outer));
	}
}
