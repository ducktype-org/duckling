// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/method.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/const.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/for.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/function.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/template_stmt.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/variable.hpp>
#include <frontend/pst_parser/elements/hierarchy/expr_holders.hpp>  // IWYU pragma: keep
#include <frontend/pst_parser/elements/hierarchy/lists/parameter_list.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_any_statement.hpp>  // IWYU pragma: keep
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_expr.hpp>  // IWYU pragma: keep
#include <frontend/pst_parser/elements/hierarchy/not_statements/wrapper_elements/identifier_wrapper.hpp>
#include <helios/hout/hout.hpp>
#include <helios/ls_utils/ls_utils.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <lsp_interface/inlay_hints.hpp>
#include <lsp_interface/pst_utils.hpp>

#include <base/collections/optional.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/entry/with_context_do.hpp>

#include <exception>
#include <iostream>
#include <string>
#include <vector>

namespace duck_ls {

	namespace {

		using namespace compiler::helios;

		/**
		 * @brief A declaration without its type written, as found in the PST: a variable or a
		 * constant without `: T`, a `for` loop variable included, or a function without `-> T`.
		 */
		struct UntypedDeclaration final {
			Hint::Kind kind;
			/// The declaration, to ask HELIOS for the symbol it declares.
			pst::Access<pst::LangElement> declaration;
			/// The code the hint goes right after.
			dia::SourcePosition anchor;
		};

		/**
		 * @brief `declaration` of a variable as an untyped declaration, or empty when its type is
		 * written.
		 *
		 * @param type_written Whether the declaration has `: T`.
		 * @param name The name of the variable, which the hint goes right after.
		 */
		base::Optional<UntypedDeclaration> untypedVariableOf(
			pst::Access<pst::LangElement>             declaration,
			bool                                      type_written,
			pst::AccessLocked<pst::IdentifierWrapper> name
		) {
			if (type_written) return {};
			auto name_element = name.illegalAccess();
			if (name_element.empty()) return {};
			return UntypedDeclaration{
				.kind        = Hint::Kind::VariableType,
				.declaration = declaration,
				.anchor      = name_element.value()->getSourcePosition().illegalAccess(),
			};
		}

		/**
		 * @brief `function`, a function or a method, as an untyped declaration, or empty when
		 * its return type is written.
		 *
		 * A template because `pst::Fun` and `pst::Method` both have `getRet` and `getParams`,
		 * but get them from no common base class.
		 */
		template<class Function>
		base::Optional<UntypedDeclaration> untypedFunctionOf(pst::Access<Function> function) {
			if (function->getRet().has_value()) return {};
			auto params = function->getParams().illegalAccess();
			if (params.empty()) return {};
			return UntypedDeclaration{
				.kind        = Hint::Kind::ReturnType,
				.declaration = function,
				.anchor      = params.value()->getSourcePosition().illegalAccess(),
			};
		}

		/**
		 * @brief `element` as an untyped declaration, or empty when it isn't one.
		 *
		 * @note Never call on an element inside a template: HELIOS logs errors when asked about
		 * one. `untypedDeclarationsIn` must not go into templates.
		 */
		base::Optional<UntypedDeclaration> untypedDeclarationOf(
			pst::Access<pst::LangElement> element
		) {
			if (auto variable = element.dynamicCast<pst::Variable>()) {
				return untypedVariableOf(
					element, variable.value()->getType().has_value(), variable.value()->getName()
				);
			}
			if (auto constant = element.dynamicCast<pst::Const>()) {
				return untypedVariableOf(
					element, constant.value()->getType().has_value(), constant.value()->getName()
				);
			}
			if (auto iteration = element.dynamicCast<pst::ForIteration>()) {
				return untypedVariableOf(
					element,
					iteration.value()->getIteratorType().illegalAccess().has_value(),
					iteration.value()->getIteratorIdentifier()
				);
			}
			if (auto function = element.dynamicCast<pst::Fun>())
				return untypedFunctionOf(function.value());
			if (auto method = element.dynamicCast<pst::Method>())
				return untypedFunctionOf(method.value());
			return {};
		}

		/**
		 * @brief The untyped declarations under `root` whose anchors overlap the
		 * range from `first` to `last`, in the order of the file.
		 */
		std::vector<UntypedDeclaration> untypedDeclarationsIn(
			pst::Access<pst::LangElement> root, usize first, usize last
		) {
			std::vector<UntypedDeclaration> found;
			forEachElementIn(root, first, last, [&](pst::Access<pst::LangElement> element) {
				// HELIOS knows types in a template only in its instances, and asking about the
				// template itself logs errors.
				if (element.dynamicCast<pst::TemplateStmt>().has_value()) return false;
				auto declaration = untypedDeclarationOf(element);
				if (declaration.has_value() && overlaps(declaration.value().anchor, first, last))
					found.push_back(declaration.value());
				return true;
			});
			return found;
		}

		/**
		 * @brief The type of the variable or constant `declaration` declares, a `for` loop
		 * variable included, or empty when HELIOS does not know it.
		 */
		base::Optional<std::string> variableTypeOf(
			query::Context& ctx, pst::Access<pst::LangElement> declaration
		) {
			auto symbol = ls::getSymbolOfStmt(ctx, declaration);
			if (!symbol.hasValue()) return {};

			auto type_result = ctx.query<QueryTypeOfSymbol>({ symbol.valueOrPanic() });
			if (!type_result->hasValue()) return {};

			return type_result->valueOrPanic().getValueType().sourceTypeName(ctx);
		}

		/**
		 * @brief The return type of the function `declaration` declares, or empty when HELIOS
		 * does not know it.
		 */
		base::Optional<std::string> returnTypeOf(
			query::Context& ctx, pst::Access<pst::LangElement> declaration
		) {
			auto symbol = ls::getSymbolOfStmt(ctx, declaration);
			if (!symbol.hasValue()) return {};

			auto decl_result = ctx.query<QueryDeclOfFun>(symbol.valueOrPanic());
			if (!decl_result->hasValue()) return {};

			return decl_result->valueOrPanic().return_type.sourceTypeName(ctx);
		}
	}

	std::vector<Hint> inlayHintsIn(
		base::Ref<compiler::frontend::SourceFile> file, usize first, usize last
	) {
		try {
			auto root = rootOf(file);
			if (root.empty()) return {};
			const auto declarations = untypedDeclarationsIn(root.value(), first, last);

			std::vector<Hint> hints;
			query::utils::withContextDo([&](query::Context& ctx) {
				for (const auto& untyped: declarations) {
					base::Optional<std::string> type;
					switch (untyped.kind) {
					case Hint::Kind::VariableType:
						type = variableTypeOf(ctx, untyped.declaration);
						break;
					case Hint::Kind::ReturnType:
						type = returnTypeOf(ctx, untyped.declaration);
						break;
					}
					if (type.empty()) continue;
					hints.push_back(
						{
							.kind   = untyped.kind,
							.anchor = untyped.anchor,
							.label  = type.value(),
						}
					);
				}
			});
			return hints;
		} catch (const std::exception& e) {
			std::cerr << "duck_ls: inlay hints failed: " << e.what() << "\n";
			return {};
		}
	}

}
