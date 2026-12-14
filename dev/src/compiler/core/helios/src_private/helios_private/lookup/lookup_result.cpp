// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "lookup_result.hpp"

#include <frontend/pst_parser/base_element/lang_parser_element.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/vector_utils.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/context/context.hpp>

#include <algorithm>
#include <ranges>

namespace compiler::helios {
	namespace {
		/**
		 * @brief The expression of the constant @p symbol, the type it holds for a constant of the
		 * meta type.
		 */
		query::QResult<Box<code::Expr>> exprOfConst(
			query::Context& ctx, SymID symbol, code::ElementOrigin origin
		) {
			UNPACK_QRESULT_CREF(
				const tsh::SymbolType& const_type =, ctx.query<QueryTypeOfSymbol>(symbol)
			);
			if (const_type.getValueType().getType().getKind() != tsh::Kind::Meta)
				return Box<code::Expr>(makeBox<code::IdentifierExpr>(ctx, origin, symbol));

			UNPACK_QRESULT_MOVE(auto value =, ctx.query<QueryConstValueOf>(symbol));
			auto type = value.get<tsh::ValueType<>>();
			CORE_ASSERT(type.has_value(), "A constant of the meta type does not hold a type.");
			return Box<code::Expr>(makeBox<code::LiteralTypeExpr>(ctx, origin, type.value()));
		}
	}

	query::QResult<Box<code::Expr>> exprOfSymbol(
		query::Context&               ctx,
		SymID                         symbol,
		code::ElementOrigin           origin,
		pst::Access<pst::LangElement> element
	) {
		switch (kind(symbol)) {
		case SymbolKind::Namespace:
		case SymbolKind::Module:
		case SymbolKind::Template:
		case SymbolKind::Variable:
		case SymbolKind::Parameter:
		case SymbolKind::Field:
		case SymbolKind::Function:
		case SymbolKind::FunctionDeclaration:
			return Box<code::Expr>(makeBox<code::IdentifierExpr>(ctx, origin, symbol));
		case SymbolKind::Const:
			return exprOfConst(ctx, symbol, origin);
		case SymbolKind::Class:
			return Box<code::Expr>(makeBox<code::LiteralTypeExpr>(
				ctx, origin, ctx.query<tsh::QueryClassType>({ symbol })
			));
		case SymbolKind::Method:
			ctx.log<dia::NotYetImplementedCodeError>(
				"Handling of access to method without a call is not implemented yet",
				element->getStablePosition()
			);
			return query::Failed();
		default:
			ctx.log<dia::PlaceholderError>(
				base::strConcat(
					"Unsupported kind of the symbol `", name(symbol), "` in chain expression."
				),
				element->getStablePosition()
			);
			return query::Failed();
		}
	}

	LookupPath LookupPath::ofSymbol(SymID symbol) { return { .symbols = { symbol } }; }

	SymID LookupPath::leaf() const {
		CORE_ASSERT(not symbols.empty(), "Lookup path has no symbols");
		return symbols.back();
	}

	bool LookupPath::constructsAccessExpr() const { return symbols.size() > 1; }

	query::QResult<Box<code::Expr>> LookupPath::asExpression(
		query::Context&                 ctx,
		code::ElementOrigin             origin,
		pst::Access<pst::LangElement>   element,
		base::Optional<Box<code::Expr>> object
	) const {
		const bool on_object = isInstanceMember(ctx, symbols.front());
		CORE_ASSERT(
			on_object == object.has_value(),
			"An object is required exactly for a path starting with an instance member."
		);

		auto members = symbols | std::views::drop(on_object ? 0 : 1);
		if_opt_none(object) {
			UNPACK_QRESULT_MOVE(auto root =, exprOfSymbol(ctx, symbols.front(), origin, element));
			object = std::move(root);
		}
		Box<code::Expr> expr = std::move(object.value());

		for (const SymID member: members) {
			if (kind(member) != SymbolKind::Field) {
				ctx.log<dia::NotYetImplementedCodeError>(
					"Handling of access to method without a call is not implemented yet",
					element->getStablePosition()
				);
				return query::Failed();
			}

			if (expr->expression_type.getValueType().getRefKind() != tsh::ReferenceKind::Direct)
				expr = makeBox<code::DerefExpr>(ctx, expr->origin.generatedFrom(), std::move(expr));
			expr = makeBox<code::AccessExpr>(ctx, origin, std::move(expr), member);
		}
		return expr;
	}

	bool LookupResult::isEmpty() const { return paths.empty(); }

	bool LookupResult::isSingle() const { return paths.size() == 1; }

	bool LookupResult::hasInaccessible() const { return not inaccessible.empty(); }

	std::vector<SymID> LookupResult::leaves() const {
		return paths | std::views::transform(&LookupPath::leaf) | std::ranges::to<std::vector>();
	}

	SymID LookupResult::uniqueLeaf() const {
		CORE_ASSERT(isSingle(), "Expected a single symbol in the lookup result");
		return paths.front().leaf();
	}

	bool LookupResult::constructsAccessExpr() const {
		return std::ranges::any_of(paths, &LookupPath::constructsAccessExpr);
	}

	LookupPath joinPaths(query::Context& ctx, LookupPath outer, const LookupPath& inner) {
		if (inner.symbols.empty() or not isInstanceMember(ctx, inner.symbols.front()))
			outer.symbols.clear();
		base::appendToVector(outer.symbols, inner.symbols);
		base::appendToVector(outer.via, inner.via);
		return outer;
	}
}
