// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "symbol_abi.hpp"

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/base_element/lang_parser_element.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/string_value.hpp>
#include <frontend/pst_parser/elements/hierarchy/lists/call_list.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/call_argument.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_statement.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/specifier_block.hpp>
#include <frontend/pst_parser/visitors/pst_visitor.hpp>
#include <helios/hout/elements/stmt.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/attributes.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>
#include <tsl/c_abi_converter.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <span>

namespace compiler::helios {

	namespace {


		/**
		 * @brief Extracts a string literal from an extern() call argument.
		 * @param ctx The query context.
		 * @param arg The call argument to extract the string from.
		 * @return The string literal value, or a query::Failed if extraction fails (there is no
		 * string literal there).
		 */
		query::QResult<base::StrID> getStrFromCallArg(
			query::Context& ctx, pst::AccessLocked<pst::CallArgument> arg
		) {
			auto call_arg = arg.unlock(ctx);

			if (call_arg->getArgName())
				throw base::NotYetImplemented("Naming arguments in extern() is not supported yet.");

			auto expr_holder
			    = call_arg->getArg().unlockIfLocked(ctx).dynamicCast<pst::ExprHolder>().value();

			auto str_lit_opt
			    = expr_holder->getExpr().unlockIfLocked(ctx).dynamicCast<pst::expr::ExprStrValue>();

			match_optional(str_lit_opt) {
				opt_none {
					ctx.log<dia::PlaceholderError>(
						"Expected string literal in extern() call argument",
						call_arg->getStablePosition()
					);
					return query::Failed();
				}
				opt_some(str_lit) { return str_lit->getValue().value; }
			}
			return query::Failed();  // unreachable
		}

		/**
		 * @brief Whether a type is valid as variadic parameter type in
		 * `@cffi_variadic_fixed_params` declaration.
		 * @return Empty value if valid, and the value that should be declared instead if invalid.
		 */
		std::expected<void, tsh::AbstractType> validateVariadicArgType(
			query::Context& ctx, tsh::AbstractType type
		) {
			using enum tsh::IntegralAbstractType::Signedness;
			using enum tsh::Kind;
			switch (type.getKind()) {
			case Bool:
			case Char:
			case Byte:
				return std::unexpected(tsh::getIntegralType(ctx, 64, Signed));
			case Integral: {
				auto int_type = type.as<tsh::IntegralAbstractType>();
				if (int_type.getSize() >= Bits(32)) return {};
				return std::unexpected(tsh::getIntegralType(ctx, 32, int_type.getSignedness()));
			}
			case Float: {
				auto float_type = type.as<tsh::FloatAbstractType>();
				if (float_type.getSize() == Bits(64)) return {};
				return std::unexpected(tsh::getFloatType(ctx, 64));
			}
			default:
				return {};
			}
		}

		/**
		 * @brief Validates variadic function declaration.
		 */
		query::QResult<u64> validateVariadicWithNFixed(
			query::Context& ctx, const HOUTFunctionDeclaration& decl, u64 fixed_params
		) {
			if (fixed_params == 0) {
				ctx.log<dia::PlaceholderError>(
					"Variadic function declaration should have at least one fixed parameter.",
					decl.origin
				);
				return query::Failed();
			}

			if (fixed_params >= decl.parameters.size()) {
				ctx.log<dia::PlaceholderError>(
					"Variadic function declaration should have at least one variadic parameter.",
					decl.origin
				);
				return query::Failed();
			}

			// Ignoring reference kind, it will be checked later, reference types in CFFI are
			// invalid. Only the variadic parameters are subject to the default argument promotions.
			for (auto& param: std::span(decl.parameters).subspan(fixed_params)) {
				auto param_result = validateVariadicArgType(ctx, param.type.getType());
				if (not param_result.has_value()) {
					ctx.log<dia::PlaceholderError>(
						base::strConcat(
							"Variadic function parameter has to be promoted. Got ",
							"`",
							param.type.sourceTypeName(ctx),
							"`, expected `",
							param_result.error().sourceTypeName(ctx),
							"`."
						),
						param.origin
					);
					return query::Failed();
				}
			}

			return fixed_params;
		}

		/**
		 * @brief Checks that every parameter type and the return type of @p decl have a C-ABI
		 * type. Each invalid one is logged at its declaration site, then the result fails. A
		 * direct `()` or `void` return type is always accepted (signifying return nothing / never
		 * return).
		 */
		query::QResult<std::monostate> checkCABISignatureTypes(
			query::Context& ctx, const HOUTFunctionDeclaration& decl
		) {
			bool is_valid = true;
			for (auto& param: decl.parameters) {
				UNPACK_QRESULT_CREF(auto& result =, ctx.query<tsl::QueryCAbiTypeOf>(param.type));
				if (not result.has_value()) {
					ctx.log<dia::PlaceholderError>(
						base::strConcat(
							"CABI function declaration has invalid parameter. Reason: `",
							result.error(),
							"`."
						),
						param.origin
					);
					is_valid = false;
				}
			}

			const auto return_kind = decl.return_type.getType().getKind();
			const bool returns_nothing
			    = decl.return_type.getRefKind() == tsh::ReferenceKind::Direct
			  and (return_kind == tsh::Kind::Unit or return_kind == tsh::Kind::Void);
			if (not returns_nothing) {
				UNPACK_QRESULT_CREF(
					auto& result =, ctx.query<tsl::QueryCAbiTypeOf>(decl.return_type)
				);
				if (not result.has_value()) {
					ctx.log<dia::PlaceholderError>(
						base::strConcat(
							"CABI function declaration has invalid return type. Reason: `",
							result.error(),
							"`."
						),
						decl.origin
					);
					is_valid = false;
				}
			}

			if (not is_valid) return query::Failed();
			return {};
		}

		QuerySymbolABI_Result getSymbolABI(
			query::Context& ctx, SymID sym, pst::Access<pst::CallList> extern_args
		) {
			std::vector<pst::AccessLocked<pst::CallArgument>> args{ extern_args->begin(),
			                                                        extern_args->end() };

			if (args.empty()) {
				ctx.log<dia::PlaceholderError>(
					"extern() requires at least one argument specifying the ABI",
					extern_args->getStablePosition()
				);
				return query::Failed();
			}

			UNPACK_QRESULT(auto first_arg =, getStrFromCallArg(ctx, args[0]));

			if (first_arg == base::StrID("C")) {
				CAbi result;

				if (args.size() > 2) {
					ctx.log<dia::PlaceholderError>(
						"Too many arguments for C ABI in extern()", extern_args->getStablePosition()
					);
					return query::Failed();
				}

				if (isFunctionLike(kind(sym))) {
					UNPACK_QRESULT_CREF(auto& declaration =, ctx.query<QueryDeclOfFun>(sym));
					// We perform a check here, because unit types are removed from LIR.
					UNPACK_QRESULT(auto _ =, checkCABISignatureTypes(ctx, declaration));


					if_opt_some(getAttribute<attributes::CFFIVariadicFunction>(sym), variadic) {
						UNPACK_QRESULT(
							auto fixed_params =,
							validateVariadicWithNFixed(ctx, declaration, variadic->fixed_params)
						);
						result.fixed_params = fixed_params;
					}
				}

				// Like `@cffi_variadic_fixed_params`, `@c_symbol_name` only means something for the
				// C ABI: on a default-ABI or `extern("DVM")` symbol it is ignored.
				if_opt_some(getAttribute<attributes::CSymbolName>(sym), link_name) {
					result.symbol_name = link_name->name;
				}

				if (args.size() == 2) {  // `extern("C" "mylib")` case
					UNPACK_QRESULT(auto lib_str_lit =, getStrFromCallArg(ctx, args[1]));
					result.library = lib_str_lit;
				}

				return result;
			} else if (first_arg == base::StrID("DVM")) {
				if (args.size() == 1)  // `extern("DVM")` case
					return DVMAbi{};
				ctx.log<dia::PlaceholderError>(
					"Too many arguments for DVM ABI in extern()", extern_args->getStablePosition()
				);
				return query::Failed();
			} else {
				ctx.log<dia::PlaceholderError>(
					"Unsupported ABI specified in extern()", extern_args->getStablePosition()
				);
				return query::Failed();
			}
		}

	}

	struct IMPLEMENT_QUERY(QuerySymbolABI, QuerySymbolABI_Result) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			// @TODO: #895 fix it when we add script based package targets
			if (isGlobalMain(key)) {
				// main is not mangled
				return CAbi{};
			}

			auto specifiers = ctx.query<QuerySpecifiersOfSymbol>(key);
			for (auto specifier_locked: *specifiers) {
				auto specifier = specifier_locked.unlock(ctx);
				if (specifier->getSpecifier().unlockIfLocked(ctx)->unwrap()
				    == pst::Keyword::Extern) {
					match_optional(specifier->getArgs()) {
						opt_some(args) { return getSymbolABI(ctx, key, args.unlockIfLocked(ctx)); }
						opt_none {
							ctx.log<dia::PlaceholderError>(
								"extern symbol requires ABI specification passed as an argument",
								specifier->getStablePosition()
							);
							return query::Failed();
						}
					}
				}
			}
			return DefaultAbi{};
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QuerySymbolABI)
}
