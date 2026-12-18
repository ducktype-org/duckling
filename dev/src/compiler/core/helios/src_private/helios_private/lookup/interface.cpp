// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "interface.hpp"

#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios_private/lookup/errors.hpp>
#include <helios_private/lookup/lookup.hpp>
#include <helios_private/lookup/lookup_in_type_interface.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/extend_cpp/variant_match.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_impl.hpp>

namespace compiler::helios {
	HInterface HInterface::ofSymbol(query::Context& ctx, SymID symbol) {
		switch (kind(symbol)) {
		case SymbolKind::Module:
			return ofModule(symbol);
		case SymbolKind::Namespace:
			return ofNamespace(symbol);
		case SymbolKind::Using:
		case SymbolKind::Import:
			CORE_PANIC(
				"Lookup inside usings and imports should never be done by their symbols directly"
			);
		case SymbolKind::Class:
			return ofTypeMeta(ctx.query<tsh::QueryClassType>(symbol));
		case SymbolKind::Variable:
		case SymbolKind::Field:
		case SymbolKind::Parameter:
		case SymbolKind::Const:
			return ofTypeInstance(
				ctx.query<QueryTypeOfSymbol>(symbol)->valueOrThrow().getValueType().getType()
			);
		default:
			ctx.log<dia::NotYetImplementedCodeError>(
				base::strConcat("Interface of the ", base::enumToStr(kind(symbol)))
			);
			query::throwFailed();
		}
	}

	CRef<query::QResult<LookupResult>> HInterface::lookup(
		query::Context& ctx, base::StrID name, AdditionalLookupParameters params
	) const {
		variant_match(data) {
			variant_case(ScopeInterface, scope) {
				return ctx.query<QueryLookupFromScope>({
					.scope           = scope.scope,
					.name            = name,
					.with_wildcards  = params.with_wildcards,
					.with_parents    = false,
					.stop_when_found = params.stop_when_found,
				});
			}
			variant_case(ScopeWithParentsInterface, scope) {
				return ctx.query<QueryLookupFromScope>({
					.scope           = scope.scope,
					.name            = name,
					.with_wildcards  = params.with_wildcards,
					.with_parents    = true,
					.stop_when_found = params.stop_when_found,
				});
			}
			variant_case(ModuleInterface, symbol) {
				return ctx.query<QueryLookupFromScope>({
					.scope           = scopeOfNamespaceLike(ctx, symbol.id),
					.name            = name,
					.with_wildcards  = params.with_wildcards,
					.with_parents    = false,
					.stop_when_found = params.stop_when_found,
				});
			}
			variant_case(NamespaceInterface, symbol) {
				return ctx.query<QueryLookupFromScope>({
					.scope           = scopeOfNamespaceLike(ctx, symbol.id),
					.name            = name,
					.with_wildcards  = params.with_wildcards,
					.with_parents    = false,
					.stop_when_found = params.stop_when_found,
				});
			}
			variant_case(TypeInstanceInterface, type) {
				return ctx.query<QueryLookupInType>(
					{ type.type, name, TypeAccessMode::Instance, params.accessing_scope }
				);
			}
			variant_case(TypeMetaInterface, type) {
				return ctx.query<QueryLookupInType>(
					{ type.type, name, TypeAccessMode::Meta, params.accessing_scope }
				);
			}
			variant_case(CustomInterface, custom) {
				return custom.custom->lookup(ctx, name, params);
			}
		}
		CORE_UNREACHABLE();
	}

	namespace {
		/**
		 * @brief Logs, as @p error_args say, that the lookup of @p name, which gave @p result,
		 * found nothing or only inaccessible symbols.
		 */
		void logEmptyLookup(
			query::Context&        ctx,
			const LookupErrorArgs& error_args,
			base::StrID            name,
			const LookupResult&    result
		) {
			CORE_ASSERT(result.isEmpty(), "The lookup found a symbol");
			if (result.hasInaccessible())
				logInaccessibleSymbols(ctx, error_args.error_position, result);
			else
				error_args.log_not_found(ctx, error_args.error_position, name);
		}

		/**
		 * @brief Logs, as @p error_args say, why the lookup of @p name, which gave @p result, did
		 * not find exactly one symbol.
		 */
		void logNotSingleLookup(
			query::Context&        ctx,
			const LookupErrorArgs& error_args,
			base::StrID            name,
			const LookupResult&    result
		) {
			CORE_ASSERT(not result.isSingle(), "The lookup found a single symbol");

			if (result.isEmpty()) {
				logEmptyLookup(ctx, error_args, name, result);
				return;
			}

			auto msg = makeBox<ShadowedVariableLookupError>(error_args.error_position);
			for (auto& leaf: result.leaves()) {
				if_opt_some(getSymRef(leaf)->maybePstElement(), pst_elem) {
					auto decl_pos = pst_elem.unlock(ctx)->getStablePosition();
					msg->addAttachedMessage(makeBox<ShadowingDeclarationNote>(decl_pos));
				}
			}
			ctx.log(std::move(msg));
		}
	}

	query::QResult<CRef<LookupPath>> HInterface::lookupExpectSingle(
		const LookupErrorArgs&     error_args,
		query::Context&            ctx,
		base::StrID                name,
		AdditionalLookupParameters params
	) const {
		UNPACK_QRESULT_CREF(CRef<LookupResult> lookup_result = &, lookup(ctx, name, params));
		if (lookup_result->isSingle()) return &lookup_result->paths.front();

		logNotSingleLookup(ctx, error_args, name, *lookup_result);
		return query::Failed();
	}

	query::QResult<CRef<LookupResult>> HInterface::lookupExpectNonEmpty(
		const LookupErrorArgs&     error_args,
		query::Context&            ctx,
		base::StrID                name,
		AdditionalLookupParameters params
	) const {
		UNPACK_QRESULT_CREF(CRef<LookupResult> lookup_result = &, lookup(ctx, name, params));
		if (not lookup_result->isEmpty()) return lookup_result;

		logEmptyLookup(ctx, error_args, name, *lookup_result);
		return query::Failed();
	}

	query::QResult<SymID> HInterface::lookupExpectSingleSym(
		const LookupErrorArgs&     error_args,
		query::Context&            ctx,
		base::StrID                name,
		AdditionalLookupParameters params
	) const {
		UNPACK_QRESULT_MOVE(
			CRef<LookupPath> path =, lookupExpectSingle(error_args, ctx, name, params)
		);
		if (path->constructsAccessExpr()) {
			ctx.log<dia::NotYetImplementedCodeError>(
				base::strConcat("Symbol '", name, "' accessed through a value used as a symbol"),
				error_args.error_position
			);
			return query::Failed();
		}
		return path->leaf();
	}

	void logInaccessibleSymbols(
		query::Context& ctx, dia::StablePosition error_position, const LookupResult& result
	) {
		auto msg = makeBox<InaccessibleSymbolLookupError>(error_position);
		for (const LookupPath& hidden: result.inaccessible) {
			if_opt_some(getSymRef(hidden.leaf())->maybePstElement(), pst_elem) {
				auto decl_pos = pst_elem.unlock(ctx)->getStablePosition();
				msg->addAttachedMessage(makeBox<InaccessibleDeclarationNote>(decl_pos));
			}
		}
		ctx.log(std::move(msg));
	}

	void logSymbolNotFound(
		query::Context& ctx, const dia::StablePosition error_position, base::StrID name
	) {
		ctx.log<dia::PlaceholderError>(
			base::strConcat("Symbol '", name, "' not found in lookup"),
			error_position,
			"",
			"symbol lookup here"
		);
	}
}
