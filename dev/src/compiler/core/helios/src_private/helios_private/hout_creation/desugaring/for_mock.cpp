// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "for_mock.hpp"

#include <helios/symbols/lang_primitives.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/kind.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/symbol_type.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/types.hpp>
#include <helios_private/hout_creation/shorthands/shorthands.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/vector_utils.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/placeholder.hpp>
#include <string_id/string_id.hpp>

// @TODO: #2095 Mock `for` loops over `List[T]` and `TemporaryRange`, see `for_mock.hpp`.
namespace compiler::helios::desugaring::for_mock {
	namespace {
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

			auto element_ref = s.call(
				s.ident(at_sym.value()),
				s.prepToPassSelf(std::move(input.collection_next_use)),
				s.ident(input.index_sym)
			);
			// The `ReusableExpr` owner goes to `__len`, `__index` doesn't read the list.
			return MockLoopParts{
				.index_start = s.defaultValue(getI64(ctx).getType()),
				.length      = s.call(
					s.ident(length_sym.value()), s.prepToPassSelf(std::move(input.iterable_reusable))
				),
				.raw_element = s.copyValue(s.deref(std::move(element_ref))),
			};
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

	base::Optional<MockLoopParts> buildMockLoopParts(MockLoopInput input) {
		switch (input.info.kind) {
		case MockIterableKind::Range:
			return buildRangeParts(input);
		case MockIterableKind::List:
			return buildListParts(input);
		}
		CORE_UNREACHABLE();
	}
}
