// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "for_mock.hpp"

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/expr_holders.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_any_statement.hpp>
#include <helios/symbols/lang_primitives.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/kind.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/symbol_type.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/types.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/hout_creation/expressions/coercions/coercions.hpp>
#include <helios_private/hout_creation/expressions/coercions/errors.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/hout_creation/shorthands/shorthands.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/vector_utils.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/placeholder.hpp>
#include <string_id/string_id.hpp>

// @TODO: #2095 Mock `for` loops over `List[T]` and `TemporaryRange`, see `for_mock.hpp`.
namespace compiler::helios::desugaring::for_mock {
	namespace {
		// What the mock `for` needs to build its loop parts.
		struct MockLoopInput final {
			query::Context&     ctx;
			MockIterableInfo    info;
			tsh::ValueType<>    iterable_type;
			bool                collection_is_l_value;
			code::ElementOrigin iterable_origin;
			Box<code::Expr>     iterable_reusable;    ///< The owner of the `ReusableExpr`.
			Box<code::Expr>     collection_next_use;  ///< Every later read of the iterable.
			SymID               index_sym;
		};

		// The per-kind pieces of a desugared `for`: the first index, the length and the element at
		// `__index` (before it is coerced to the iterator type).
		struct MockLoopParts final {
			Box<code::Expr> index_start;
			Box<code::Expr> length;
			Box<code::Expr> raw_element;
		};

		tsh::ValueType<> getI64(query::Context& ctx) {
			return tsh::ValueType<>::direct(
				tsh::getIntegralType(ctx, 64, tsh::IntegralAbstractType::Signedness::Signed)
			);
		}

		/**
		 * @brief Returns the result type of the method @p method_sym, or an empty optional when
		 * the symbol is not a function.
		 */
		base::Optional<tsh::ValueType<>> methodResultType(query::Context& ctx, SymID method_sym) {
			auto type
			    = ctx.query<QueryTypeOfSymbol>(method_sym)->valueOrThrow().getValueType().getType();
			if (type.getKind() != tsh::Kind::Function) return {};
			return type.as<tsh::FunctionAbstractType>().getResultType();
		}

		/**
		 * @brief Looks up the single read-only method named @p method_name on @p type: overloads
		 * returning a `ref mut` (e.g. `mut fun at`) are skipped, as the loop only reads. Returns
		 * an empty optional when no such method is left, or more than one is.
		 */
		base::Optional<SymID> lookupSingleMethod(
			query::Context& ctx, tsh::AbstractType type, std::string_view method_name
		) {
			auto leaves = HInterface::ofTypeInstance(type)
			                  .lookup(ctx, base::StrID(method_name))
			                  ->valueOrThrow()
			                  .leaves();
			base::filterVectorInPlace(leaves, [&](const SymID& sym) {
				auto result_type = methodResultType(ctx, sym);
				if_opt_none(result_type) return true;
				return result_type->getViewAccess() != tsh::ViewAccess::ReadWrite;
			});
			if (leaves.size() != 1) return {};
			return leaves.front();
		}

		bool isTemporaryRangeType(query::Context& ctx, tsh::AbstractType type) {
			if (not isLanguagePrimitivePresent(ctx, LanguagePrimitive::TemporaryRange))
				return false;
			const SymID range_sym
			    = getLanguagePrimitiveSymID(ctx, LanguagePrimitive::TemporaryRange);
			return type == tsh::AbstractType(ctx.query<tsh::QueryClassType>(range_sym));
		}

		/**
		 * @brief Returns `T` when @p type is `List[T]`. The element type is read from the
		 * return type of `at()` (`ref T`), then confirmed by baking `List[T]` again.
		 */
		base::Optional<tsh::ValueType<>> listElementType(
			query::Context& ctx, tsh::AbstractType type
		) {
			if (not isLanguagePrimitivePresent(ctx, LanguagePrimitive::List)) return {};
			// Cheap filter, so other classes with an `at()` method don't bake a `List`.
			if (name(type.as<tsh::ClassAbstractType>().getSymbol()) != base::StrID("List"))
				return {};

			auto at_sym = lookupSingleMethod(ctx, type, "at");
			if_opt_none(at_sym) return {};
			auto result_type = methodResultType(ctx, at_sym.value());
			if_opt_none(result_type) return {};
			if (result_type->getRefKind() != tsh::ReferenceKind::Ref) return {};
			auto element_type = result_type->toDirect();

			const SymID baked_list
			    = bakeLanguagePrimitiveWithTypes(ctx, LanguagePrimitive::List, { element_type });
			if (type != tsh::AbstractType(ctx.query<tsh::QueryClassType>(baked_list))) return {};
			return element_type;
		}

		/**
		 * @brief The method of the `List` (or field of the `TemporaryRange`) the desugaring
		 * relies on. Logs an error when the standard library doesn't provide it.
		 */
		base::Optional<SymID> requireMember(
			const MockLoopInput& input, std::string_view member_name, bool is_method
		) {
			query::Context& ctx  = input.ctx;
			const auto      type = input.iterable_type.getType();

			base::Optional<SymID> member;
			if (is_method) {
				member = lookupSingleMethod(ctx, type, member_name);
			} else {
				const auto& fields
				    = type.getInterface(ctx)->getElementsWithName(base::StrID(member_name));
				if (fields.size() == 1) member = fields.front().getSymbol();
			}

			if_opt_none(member) {
				ctx.log<dia::PlaceholderError>(
					base::strConcat(
						"`for` over '",
						input.iterable_type.sourceTypeName(ctx),
						"' needs exactly one `",
						member_name,
						is_method ? "` method." : "` field."
					),
					input.iterable_origin.getSourcePosition(ctx)
				);
			}
			return member;
		}

		// If the iterable is an l-value the reusable holds a reference to it, so references are
		// dereferenced before the range is accessed.
		Box<code::Expr> derefCollection(const MockLoopInput& input, Box<code::Expr> collection) {
			bool needs_deref = input.iterable_type.getRefKind() != tsh::ReferenceKind::Direct
			                || input.collection_is_l_value;
			if (needs_deref)
				return makeBox<code::DerefExpr>(
					input.ctx, code::generatedOrigin(), std::move(collection)
				);
			return collection;
		}

		// __index = __range.start; __len = __range.end; element = __index
		base::Optional<MockLoopParts> buildRangeParts(MockLoopInput& input) {
			code::shorthands::Shorthand s{ input.ctx };

			auto start_sym = requireMember(input, "start", false);
			auto end_sym   = requireMember(input, "end", false);
			if (not start_sym.has_value() or not end_sym.has_value()) return {};

			// The `ReusableExpr` owner goes to `__index`, which is initialized first.
			return MockLoopParts{
				.index_start = s.access(
					derefCollection(input, std::move(input.iterable_reusable)), start_sym.value()
				),
				.length = s.access(
					derefCollection(input, std::move(input.collection_next_use)), end_sym.value()
				),
				.raw_element = s.ident(input.index_sym),
			};
		}

		// __index = 0; __len = __collection.length(); element = copy __collection.at(__index)
		base::Optional<MockLoopParts> buildListParts(MockLoopInput& input) {
			query::Context&             ctx = input.ctx;
			code::shorthands::Shorthand s{ ctx };

			auto length_sym = requireMember(input, "length", true);
			auto at_sym     = requireMember(input, "at", true);
			if (not length_sym.has_value() or not at_sym.has_value()) return {};

			// `at()` returns `ref T`, and a non-trivial `T` can't be copied out of a reference
			// implicitly, so the copy is spelled out here.
			const auto& element_type = input.info.element_type;
			if (not element_type.isCopyable(ctx)) {
				ctx.log<dia::PlaceholderError>(
					base::strConcat(
						"`for` over a `List` copies every element, but `",
						element_type.sourceTypeName(ctx),
						"` cannot be copied."
					),
					input.iterable_origin.getSourcePosition(ctx)
				);
				return {};
			}

			// The calls carry the iterable's origin, so a panic inside them points at the loop.
			auto element_ref = code::shorthands::withOrigin(
				input.iterable_origin,
				s.call(
					s.ident(at_sym.value()),
					s.prepToPassSelf(std::move(input.collection_next_use)),
					s.ident(input.index_sym)
				)
			);
			// The `ReusableExpr` owner goes to `__len`, `__index` doesn't read the list.
			return MockLoopParts{
				.index_start = s.defaultValue(getI64(ctx).getType()),
				.length      = code::shorthands::withOrigin(
					input.iterable_origin,
					s.call(
						s.ident(length_sym.value()),
						s.prepToPassSelf(std::move(input.iterable_reusable))
					)
				),
				.raw_element = s.copyValue(s.deref(std::move(element_ref))),
			};
		}

		base::Optional<MockLoopParts> buildMockLoopParts(MockLoopInput input) {
			switch (input.info.kind) {
			case MockIterableKind::Range:
				return buildRangeParts(input);
			case MockIterableKind::List:
				return buildListParts(input);
			}
			CORE_UNREACHABLE();
		}

		// let <iter> = <raw_element>;
		// <body>;
		base::Optional<code::CodeBlock> buildWhileBody(
			query::Context&       ctx,
			pst::Access<pst::For> stmt,
			Box<code::Expr>       raw_element,
			SymID                 iter_sym,
			tsh::ValueType<>      iter_type,
			code::ElementOrigin   iterator_origin,
			const BodyProcessor&  process_body
		) {
			auto iter_pst_pos     = stmt->getIteration()
			                            .unlockIfLocked(ctx)
			                            ->getIterable()
			                            .unlockIfLocked(ctx)
			                            ->getStablePosition();
			auto element_sym_type = raw_element->expression_type.getValueType();
			auto element_expr     = coercions::coerceFromBox(
				ctx,
				std::move(raw_element),
				iter_type,
				iter_pst_pos,
				{},
				coercions::CoercionErrorOverrides{
					.incompatible_types = [&] -> Box<dia::MessageBase> {
						return makeBox<dia::PlaceholderError>(
							base::strConcat(
								"Cannot coerce collection element type '",
								element_sym_type.sourceTypeName(ctx),
								"' to iterator type '",
								iter_type.sourceTypeName(ctx),
								"'."
							),
							iter_pst_pos
						);
					},
				}
			);
			if (element_expr.hasFailed()) return {};

			code::CodeBlock body{};
			body.statements.emplace_back(
				makeBox<code::VariableStmt>(
					iterator_origin, std::move(element_expr.valueOrPanic()), iter_type, iter_sym
				)
			);
			auto user_body = process_body(stmt->getBody());
			for (auto& s: user_body.statements) body.statements.emplace_back(std::move(s));
			return body;
		}

		// __idx = __idx + 1; this runs after the body and on continue.
		Box<code::Stmt> buildForStep(query::Context& ctx, SymID idx_sym) {
			code::shorthands::Shorthand s{ ctx };
			return makeBox<code::AssignmentStmt>(
				code::generatedOrigin(),
				s.ident(idx_sym),
				s.binOp(
					s.ident(idx_sym),
					code::BuiltinBinary::IntegerAdd,
					s.litNum(i64{ 1 }, getI64(ctx).getType())
				)
			);
		}
	}

	base::Optional<MockIterableInfo> getMockIterableInfo(
		query::Context& ctx, const tsh::ValueType<>& iterable_type
	) {
		const auto type = iterable_type.getType();
		if (type.getKind() != tsh::Kind::Class) return {};
		if (isTemporaryRangeType(ctx, type))
			return MockIterableInfo{ .kind = MockIterableKind::Range, .element_type = getI64(ctx) };
		if (auto element_type = listElementType(ctx, type))
			return MockIterableInfo{
				.kind         = MockIterableKind::List,
				.element_type = element_type.value(),
			};
		return {};
	}

	bool isMockFor(query::Context& ctx, pst::Access<pst::For> stmt) {
		auto iterable_pst
		    = stmt->getIteration().unlockIfLocked(ctx)->getIterable().unlockIfLocked(ctx);
		auto iterable_hout_res = ctx.query<QueryHoutOfExpr>({ iterable_pst->getExpr() });
		if (iterable_hout_res->hasFailed()) return false;
		const auto& iterable_type
		    = iterable_hout_res->valueOrThrow()->expression_type.getValueType();
		return getMockIterableInfo(ctx, iterable_type).has_value();
	}

	base::Optional<code::BlockStmt> desugarMockFor(
		query::Context&       ctx,
		pst::Access<pst::For> stmt,
		base::Optional<SymID> control_flow_id,
		const BodyProcessor&  process_body
	) {
		code::shorthands::Shorthand s{ ctx };
		const auto                  gen = code::generatedOrigin();

		// Get the iterable and its type.
		auto iteration         = stmt->getIteration().unlockIfLocked(ctx);
		auto iterable_pst      = iteration->getIterable().unlockIfLocked(ctx);
		auto iterable_hout_res = ctx.query<QueryHoutOfExpr>({ iterable_pst->getExpr() });
		if (iterable_hout_res->hasFailed()) return {};

		Box<code::Expr>  iterable_hout = iterable_hout_res->valueOrThrow()->clone();
		tsh::ValueType<> iterable_type = iterable_hout->expression_type.getValueType();
		bool             collection_is_l_value
		    = iterable_hout->expression_type.getValueCategory().canBeAssignedTo();
		auto info = getMockIterableInfo(ctx, iterable_type);
		CORE_ASSERT(info.has_value(), "desugarMockFor called for a non-mock iterable");

		// Get the needed symbols.
		ForGeneratedSymbols symbols = getForGeneratedSymbols(ctx, stmt);
		tsh::ValueType<>    iter_type
		    = ctx.query<QueryTypeOfSymbol>(symbols.iterator)->valueOrThrow().getValueType();

		// The iterable is evaluated once; an l-value is reached through a reference.
		if (collection_is_l_value) iterable_hout = s.refOf(std::move(iterable_hout));
		auto iterable_reusable = makeBox<code::ReusableExpr>(ctx, std::move(iterable_hout), true);
		auto iterable_next_use = iterable_reusable->nextUse();

		auto parts = buildMockLoopParts(
			{
				.ctx                   = ctx,
				.info                  = info.value(),
				.iterable_type         = iterable_type,
				.collection_is_l_value = collection_is_l_value,
				.iterable_origin       = code::pstOrigin(iterable_pst),
				.iterable_reusable     = std::move(iterable_reusable),
				.collection_next_use   = std::move(iterable_next_use),
				.index_sym             = symbols.index,
			}
		);
		if_opt_none(parts) return {};

		auto while_body = buildWhileBody(
			ctx,
			stmt,
			std::move(parts->raw_element),
			symbols.iterator,
			iter_type,
			code::pstOrigin(iteration->getIteratorIdentifier().unlockIfLocked(ctx)),
			process_body
		);
		if_opt_none(while_body) return {};

		// var __index : i64 = <index_start>;
		// let __len : i64 = <length>;
		// while (__index < __len) {
		//     let <iter> = <raw_element>;
		//     <body>;
		//     __index = __index + 1;
		// }
		const auto      loop_origin = code::pstOrigin(stmt);
		code::CodeBlock outer{};
		outer.statements.emplace_back(
			makeBox<code::VariableStmt>(
				gen, std::move(parts->index_start), getI64(ctx), symbols.index
			)
		);
		outer.statements.emplace_back(
			makeBox<code::VariableStmt>(gen, std::move(parts->length), getI64(ctx), symbols.length)
		);
		outer.statements.emplace_back(
			makeBox<code::WhileStmt>(
				loop_origin,
				s.binOp(
					s.ident(symbols.index), code::BuiltinBinary::IntegerLt, s.ident(symbols.length)
				),
				std::move(while_body.value()),
				control_flow_id,
				code::ControlFlowKind::For,
				buildForStep(ctx, symbols.index)
			)
		);

		// A block, so the generated names don't collide with a second `for` in the same function.
		return code::BlockStmt(loop_origin, std::move(outer));
	}
}
