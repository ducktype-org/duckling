// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "lang_primitives.hpp"

#include <frontend/module_tree/queries.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/templates/templates.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <unordered_map>

namespace compiler::helios {
	namespace {
		/**
		 * @brief The standard-library location of a language primitive: the package id, the module
		 * path within it, the namespace path inside the file, and the name of the element to look up.
		 */
		struct PrimitivePath final {
			std::string              package_id;
			std::vector<std::string> path;
			std::vector<std::string> namespaces;
			std::string              element;
		};

		const std::unordered_map<LanguagePrimitive, PrimitivePath>& primitivePaths() {
			static const std::unordered_map<LanguagePrimitive, PrimitivePath> paths{
				{ LanguagePrimitive::Panic,
				  { .package_id = "core",
				    .path       = { "panicking" },
				    .namespaces = {},
				    .element    = "panic" } },
				{ LanguagePrimitive::PowInt,
				  { .package_id = "std",
				    .path       = { "math" },
				    .namespaces = { "impl" },
				    .element    = "powi" } },
				{ LanguagePrimitive::PowF32,
				  { .package_id = "std",
				    .path       = { "math" },
				    .namespaces = { "libm_forward", "pow_funcs" },
				    .element    = "powf" } },
				{ LanguagePrimitive::PowF64,
				  { .package_id = "std",
				    .path       = { "math" },
				    .namespaces = { "libm_forward", "pow_funcs" },
				    .element    = "pow" } },
				{ LanguagePrimitive::String,
				  { .package_id = "core",
				    .path       = { "containers" },
				    .namespaces = {},
				    .element    = "String" } },
				{ LanguagePrimitive::StringifyStr,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyStr" } },
				{ LanguagePrimitive::StringifyChar,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyChar" } },
				{ LanguagePrimitive::StringifyBool,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyBool" } },
				{ LanguagePrimitive::StringifyI64,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyI64" } },
				{ LanguagePrimitive::StringifyU64,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyU64" } },
				{ LanguagePrimitive::StringifyF64,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyF64" } },
				{ LanguagePrimitive::StringifyPtr,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyPtr" } },
				{ LanguagePrimitive::StringifyManyPtr,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyManyPtr" } },
				{ LanguagePrimitive::StringifyCPtr,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyCPtr" } },
				{ LanguagePrimitive::StringifySlice,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifySlice" } },
				{ LanguagePrimitive::StringifyStaticArray,
				  { .package_id = "core",
				    .path       = { "stringification" },
				    .namespaces = {},
				    .element    = "stringifyStaticArray" } },
				{ LanguagePrimitive::WriteString,
				  { .package_id = "core",
				    .path       = { "primitive_io" },
				    .namespaces = {},
				    .element    = "writeString" } },
				{ LanguagePrimitive::HashU64,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashU64" } },
				{ LanguagePrimitive::HashI64,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashI64" } },
				{ LanguagePrimitive::HashF64,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashF64" } },
				{ LanguagePrimitive::HashChar,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashChar" } },
				{ LanguagePrimitive::HashBool,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashBool" } },
				{ LanguagePrimitive::HashPtr,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashPtr" } },
				{ LanguagePrimitive::HashManyPtr,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashManyPtr" } },
				{ LanguagePrimitive::HashCPtr,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashCPtr" } },
				{ LanguagePrimitive::HashSlice,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashSlice" } },
				{ LanguagePrimitive::HashStaticArray,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "hashStaticArray" } },
				{ LanguagePrimitive::HashCombine,
				  { .package_id = "core",
				    .path       = { "hashing" },
				    .namespaces = {},
				    .element    = "combine" } },
				{ LanguagePrimitive::BoxAlloc,
				  { .package_id = "core",
				    .path       = { "containers" },
				    .namespaces = {},
				    .element    = "boxAlloc" } },
				{ LanguagePrimitive::BoxFree,
				  { .package_id = "core",
				    .path       = { "containers" },
				    .namespaces = {},
				    .element    = "boxFree" } },
				{ LanguagePrimitive::OptionalNone,
				  { .package_id = "core",
				    .path       = { "optional" },
				    .namespaces = { "optional_primitives" },
				    .element    = "None" } },
				{ LanguagePrimitive::OptionalValue,
				  { .package_id = "core",
				    .path       = { "optional" },
				    .namespaces = { "optional_primitives" },
				    .element    = "value" } },
				{ LanguagePrimitive::OptionalValueOr,
				  { .package_id = "core",
				    .path       = { "optional" },
				    .namespaces = { "optional_primitives" },
				    .element    = "valueOr" } },
				{ LanguagePrimitive::OptionalNonEmpty,
				  { .package_id = "core",
				    .path       = { "optional" },
				    .namespaces = { "optional_primitives" },
				    .element    = "nonEmpty" } },
				{ LanguagePrimitive::OptionalIsEmpty,
				  { .package_id = "core",
				    .path       = { "optional" },
				    .namespaces = { "optional_primitives" },
				    .element    = "isEmpty" } },
				{ LanguagePrimitive::OptionalReset,
				  { .package_id = "core",
				    .path       = { "optional" },
				    .namespaces = { "optional_primitives" },
				    .element    = "reset" } },
				// @TODO: #2095 Remove with the mock `for` over `List` and `TemporaryRange`.
				{ LanguagePrimitive::List,
				  { .package_id = "core",
				    .path       = { "containers" },
				    .namespaces = {},
				    .element    = "List" } },
				{ LanguagePrimitive::TemporaryRange,
				  { .package_id = "core",
				    .path       = { "temporary_range" },
				    .namespaces = {},
				    .element    = "TemporaryRange" } },
			};
			return paths;
		}

		base::MBox<HInterface> lookupInterfaceOfNamespacePath(
			query::Context&                 ctx,
			base::Box<HInterface>           current,
			const std::vector<std::string>& namespaces
		) {
			if (namespaces.empty()) return std::move(current);

			const auto& lookup_result
			    = current->lookup(ctx, base::StrID{ namespaces.front() })->valueOrThrow();
			if (!lookup_result.isSingle()) return nullptr;

			auto next = lookup_result.uniqueLeaf();

			return lookupInterfaceOfNamespacePath(
				ctx,
				base::makeBox<HInterface>(HInterface::ofNamespace(next)),
				std::vector<std::string>(namespaces.begin() + 1, namespaces.end())
			);
		}

		/**
		 * @brief Resolves the symbols a language primitive refers to. Returns an empty list when
		 * the module or the element is absent (e.g. a no-std build). Never logs an error.
		 */
		std::vector<SymID> lookupPrimitiveSymbols(query::Context& ctx, LanguagePrimitive primitive) {
			const auto it = primitivePaths().find(primitive);
			if (it == primitivePaths().end()) CORE_PANIC("Unknown language primitive: ", primitive);
			const PrimitivePath& location = it->second;

			std::vector<base::StrID> path_str_ids
			    = location.path
			    | std::views::transform([](const std::string& s) { return base::StrID(s); })
			    | std::ranges::to<std::vector>();

			auto module_opt = frontend::getModuleByAbsolutePath(
				ctx, base::StrID(location.package_id), path_str_ids
			);
			if_opt_none(module_opt) return {};
			auto linked_scope = queryRootScopeOfMainModuleFile(ctx, module_opt.value());

			auto namespace_interface
			    = lookupInterfaceOfNamespacePath(
					  ctx,
					  base::makeBox<HInterface>(HInterface::ofScope(linked_scope)),
					  location.namespaces
				)
			          .toOptBox();
			if_opt_none(namespace_interface) return {};

			return namespace_interface.value()
			    ->lookup(ctx, base::StrID(location.element), { .with_wildcards = false })
			    ->valueOrThrow()
			    .leaves();
		}
	}

	bool isLanguagePrimitivePresent(query::Context& ctx, LanguagePrimitive primitive) {
		return not lookupPrimitiveSymbols(ctx, primitive).empty();
	}

	struct IMPLEMENT_QUERY(QueryLanguagePrimitiveSymIDs, query::QResult<std::vector<SymID>>) {
		static auto provide(query::Context& ctx, QKey key) -> PResult {
			auto symbols = lookupPrimitiveSymbols(ctx, key.primitive);
			if (symbols.empty()) {
				ctx.log<dia::PlaceholderError>(base::strConcat(
					"Can't find symbol for language primitive '", key.primitive, "'"
				));
				return query::Failed();
			}
			return symbols;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryLanguagePrimitiveSymIDs);

	SymID getLanguagePrimitiveSymID(query::Context& ctx, LanguagePrimitive primitive) {
		const auto& symbols
		    = ctx.query<QueryLanguagePrimitiveSymIDs>({ primitive })->valueOrThrow();
		if (symbols.size() > 1) {
			ctx.log<dia::PlaceholderError>(
				base::strConcat("Found multiple primitives with the symbol name '", primitive, "'")
			);
			query::throwFailed();
		}
		return symbols.front();
	}

	SymID bakeLanguagePrimitive(
		query::Context&                    ctx,
		LanguagePrimitive                  primitive,
		std::vector<ctv::CompileTimeValue> ctv_arguments
	) {
		const SymID template_sym = getLanguagePrimitiveSymID(ctx, primitive);

		const templates::TemplateBakeKey key{
			.template_sym_id    = template_sym,
			.template_arguments = std::move(ctv_arguments),
		};
		return ctx.query<templates::QueryBakeTemplateSymID>(key).valueOrThrow();
	}

	SymID bakeLanguagePrimitiveWithTypes(
		query::Context&               ctx,
		LanguagePrimitive             primitive,
		std::vector<tsh::ValueType<>> type_arguments
	) {
		std::vector ctv_args
		    = type_arguments
		    | std::views::transform([](auto& type) { return ctv::CompileTimeValue(type); })
		    | std::ranges::to<std::vector>();
		return bakeLanguagePrimitive(ctx, primitive, std::move(ctv_args));
	}

	std::vector<SymID> bakeLanguagePrimitiveOverloadsWithTypes(
		query::Context&               ctx,
		LanguagePrimitive             primitive,
		std::vector<tsh::ValueType<>> type_arguments
	) {
		const auto& template_syms
		    = ctx.query<QueryLanguagePrimitiveSymIDs>({ primitive })->valueOrThrow();

		std::vector ctv_args
		    = type_arguments
		    | std::views::transform([](auto& type) { return ctv::CompileTimeValue(type); })
		    | std::ranges::to<std::vector>();

		std::vector<SymID> overloads;
		for (const SymID template_sym: template_syms) {
			const templates::TemplateBakeKey key{
				.template_sym_id    = template_sym,
				.template_arguments = ctv_args,
			};
			overloads.push_back(ctx.query<templates::QueryBakeTemplateSymID>(key).valueOrThrow());
		}
		return overloads;
	}

	tsh::ValueType<> getOptionalNoneType(query::Context& ctx) {
		const SymID none_sym = getLanguagePrimitiveSymID(ctx, LanguagePrimitive::OptionalNone);
		return tsh::ValueType<>::direct(ctx.query<tsh::QueryClassType>(none_sym));
	}

	tsh::VariantAbstractType getOptionalType(query::Context& ctx, tsh::ValueType<> value_type) {
		return ctx.query<tsh::QueryOptionalType>({ value_type });
	}
}
