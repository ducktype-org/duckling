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
#include <frontend/pst_parser/elements/hierarchy/not_statements/call_argument.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_any_statement.hpp>  // IWYU pragma: keep
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block_or_expr.hpp>  // IWYU pragma: keep
#include <frontend/pst_parser/elements/hierarchy/not_statements/expr_element.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/wrapper_elements/identifier_wrapper.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/hout/hout.hpp>
#include <helios/hout/origin.hpp>
#include <helios/ls_utils/ls_utils.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios/utils/hout_walker_generic.hpp>
#include <lsp_interface/inlay_hints.hpp>
#include <lsp_interface/pst_utils.hpp>

#include <base/collections/optional.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/entry/with_context_do.hpp>

#include <algorithm>
#include <concepts>
#include <exception>
#include <functional>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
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
		 * @brief `element` as an untyped declaration, or empty when it isn't one.
		 *
		 * @note Never call on an element inside a template: HELIOS logs errors when asked about
		 * one. `untypedDeclarationsIn` must not go into templates.
		 */
		base::Optional<UntypedDeclaration> untypedDeclarationOf(
			pst::Access<pst::LangElement> element
		) {
			auto untyped_variable_of
			    = [&](
					  bool type_written, pst::AccessLocked<pst::IdentifierWrapper> name
				  ) -> base::Optional<UntypedDeclaration> {
				if (type_written) return {};
				auto name_element = name.illegalAccess();
				if (name_element.empty()) return {};
				return UntypedDeclaration{
					.kind        = Hint::Kind::VariableType,
					.declaration = element,
					.anchor      = name_element.value()->getSourcePosition().illegalAccess(),
				};
			};

			// A template, because `pst::Fun` and `pst::Method` both have `getRet` and
			// `getParams`, but no common base class with them.
			auto untyped_function_of = [&]<class Function>(
										   pst::Access<Function> function
									   ) -> base::Optional<UntypedDeclaration> {
				if (function->getRet().has_value()) return {};
				auto params = function->getParams().illegalAccess();
				if (params.empty()) return {};
				return UntypedDeclaration{
					.kind        = Hint::Kind::ReturnType,
					.declaration = element,
					.anchor      = params.value()->getSourcePosition().illegalAccess(),
				};
			};

			if (auto variable = element.dynamicCast<pst::Variable>()) {
				return untyped_variable_of(
					variable.value()->getType().has_value(), variable.value()->getName()
				);
			}
			if (auto constant = element.dynamicCast<pst::Const>()) {
				return untyped_variable_of(
					constant.value()->getType().has_value(), constant.value()->getName()
				);
			}
			if (auto iteration = element.dynamicCast<pst::ForIteration>()) {
				return untyped_variable_of(
					iteration.value()->getIteratorType().illegalAccess().has_value(),
					iteration.value()->getIteratorIdentifier()
				);
			}
			if (auto function = element.dynamicCast<pst::Fun>())
				return untyped_function_of(function.value());
			if (auto method = element.dynamicCast<pst::Method>())
				return untyped_function_of(method.value());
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

		/**
		 * @brief The positional arguments of a file, as found in the PST, like `1` in
		 * `f(1, n = 2)`.
		 */
		struct PositionalArguments final {
			/// The code point offsets where the positional arguments start, in the whole file;
			/// none for a named argument like `n = 2`.
			std::set<usize> starts;
			/// The outermost expressions around the positional arguments in the range, in the
			/// order of the file, each once.
			std::vector<pst::Access<pst::ExprElement>> top_expressions;
		};

		/**
		 * @brief The positional arguments of `file`, whose PST is under `root`, with the
		 * expressions around the ones in the range from `first` to `last`.
		 */
		PositionalArguments positionalArgumentsIn(
			base::Ref<compiler::frontend::SourceFile> file,
			pst::Access<pst::LangElement>             root,
			usize                                     first,
			usize                                     last
		) {
			PositionalArguments found;
			std::set<usize>     seen_expressions;
			forEachElementIn(
				root,
				0,
				std::numeric_limits<usize>::max(),
				[&](pst::Access<pst::LangElement> element) {
					// HELIOS knows calls in a template only in its instances.
					if (element.dynamicCast<pst::TemplateStmt>().has_value()) return false;
					auto argument = element.dynamicCast<pst::CallArgument>();
					if (argument.empty() || argument.value()->isNamedArg()) return true;
					auto value = argument.value()->getArg().illegalAccess();
					if (value.empty()) return true;

					const auto position = value.value()->getSourcePosition().illegalAccess();
					found.starts.insert(position.getStart());
					if (!overlaps(position, first, last)) return true;

					auto top = getPstPath(file, position.getStart()).top_expression;
					if (top.empty()) return true;
					const auto top_start
				        = top.value()->getSourcePosition().illegalAccess().getStart();
					if (seen_expressions.insert(top_start).second)
						found.top_expressions.push_back(top.value());
					return true;
				}
			);
			return found;
		}

		/**
		 * @brief A positional argument of a call, with the name of the parameter it goes to.
		 */
		struct ArgumentOfCall final {
			dia::SourcePosition position;
			std::string         parameter;
			/// Whether the argument is a variable or a field with the parameter's name, like `n`
			/// or `p.n` for the parameter `n`: a hint would only repeat it.
			bool repeats_parameter;
		};

		/**
		 * @brief Whether `argument` is a variable or a field named `parameter`, also under a
		 * dereference or a reference HELIOS adds.
		 */
		bool isNamed(const code::Expr& argument, base::StrID parameter) {
			const code::Expr* written = &argument;
			while (written->origin.isGenerated())
				if (const auto* deref = dynamic_cast<const code::DerefExpr*>(written))
					written = deref->inner.get();
				else if (const auto* ref = dynamic_cast<const code::RefOfExpr*>(written))
					written = ref->inner.get();
				else
					break;
			if (const auto* identifier = dynamic_cast<const code::IdentifierExpr*>(written))
				return name(identifier->symbol) == parameter;
			if (const auto* access = dynamic_cast<const code::AccessExpr*>(written))
				return name(access->field) == parameter;
			return false;
		}

		/**
		 * @brief The positional arguments of `call` in the file of `in_file`, in order, each
		 * with its parameter, or none when `call` does not call a function by its name, as for
		 * an operator or a function kept in a variable. Named arguments, default values and the
		 * `self` of a method call are left out.
		 */
		std::vector<ArgumentOfCall> positionalArgumentsOf(
			query::Context&            ctx,
			const code::CallExpr&      call,
			const dia::SourcePosition& in_file,
			const std::set<usize>&     positional_starts
		) {
			const auto* callee = dynamic_cast<const code::IdentifierExpr*>(call.callee.get());
			// `QueryDeclOfFun` takes only functions, and a variable can hold one too.
			if (callee == nullptr || !isFunctionLike(kind(callee->symbol))) return {};

			auto declaration = ctx.query<QueryDeclOfFun>(callee->symbol);
			if (!declaration->hasValue()) return {};
			const auto& function = declaration->valueOrPanic();
			if (function.operatoriness != HOUTFunctionDeclaration::Operatoriness::None) return {};

			std::vector<ArgumentOfCall> found;
			// HELIOS orders the arguments of a call like the parameters.
			for (usize i = 0; i < call.arguments.size() && i < function.parameters.size(); i++) {
				const auto parameter = function.parameters.at(i).name;
				if (parameter == base::StrID("self")) continue;

				const auto& argument = *call.arguments.at(i);
				auto        position = argument.origin.getSourcePosition(ctx);
				if (!position.has_value()) continue;
				if (position.value().getSource().get() != in_file.getSource().get()) continue;
				if (!positional_starts.contains(position.value().getStart())) continue;

				found.push_back(
					{
						.position          = position.value(),
						.parameter         = std::string{ parameter.strView() },
						.repeats_parameter = isNamed(argument, parameter),
					}
				);
			}
			return found;
		}

		/**
		 * @brief The parameter name hints for the positional arguments in the range from
		 * `first` to `last`.
		 */
		std::vector<Hint> parameterNamesIn(
			query::Context& ctx, const PositionalArguments& arguments, usize first, usize last
		) {
			std::vector<Hint> hints;
			// The starts of the arguments with a hint already, so that none gets two: a call
			// can be in the HOUT of more than one of `arguments.top_expressions`.
			std::set<usize> hinted;
			for (const auto& top_expression: arguments.top_expressions) {
				auto hout = ls::getHoutExpr(ctx, top_expression);
				if (!hout->hasValue()) continue;
				const auto in_file = top_expression->getSourcePosition().illegalAccess();

				code::walkExprTree(*hout->valueOrPanic(), [&](const auto& node) {
					using Node = std::remove_cvref_t<decltype(node)>;
					if constexpr (std::same_as<Node, code::CallExpr>) {
						const auto call_arguments
						    = positionalArgumentsOf(ctx, node, in_file, arguments.starts);
						for (usize i = 0; i < call_arguments.size(); i++) {
							const auto& argument = call_arguments.at(i);
							if (argument.repeats_parameter) continue;
							if (!overlaps(argument.position, first, last)) continue;
							if (!hinted.insert(argument.position.getStart()).second) continue;

							Hint hint{
								.kind   = Hint::Kind::ParameterName,
								.anchor = argument.position,
								.label  = argument.parameter,
							};
							for (usize j = i; j < call_arguments.size(); j++) {
								hint.argument_names.emplace_back(
									call_arguments.at(j).position, call_arguments.at(j).parameter
								);
							}
							hints.push_back(std::move(hint));
						}
					}
				});
			}
			return hints;
		}

		/**
		 * @brief Where `hint` shows in the file.
		 */
		usize offsetOf(const Hint& hint) {
			if (hint.kind == Hint::Kind::ParameterName) return hint.anchor.getStart();
			return hint.anchor.getEnd() + 1;
		}
	}

	std::vector<Hint> inlayHintsIn(
		base::Ref<compiler::frontend::SourceFile> file, usize first, usize last
	) {
		try {
			auto root = rootOf(file);
			if (root.empty()) return {};
			const auto declarations = untypedDeclarationsIn(root.value(), first, last);
			const auto arguments    = positionalArgumentsIn(file, root.value(), first, last);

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
					case Hint::Kind::ParameterName:
						// `untypedDeclarationsIn` finds no such hints; `parameterNamesIn` does.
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
				for (auto& hint: parameterNamesIn(ctx, arguments, first, last))
					hints.push_back(std::move(hint));
			});
			// The two walks find hints in their own orders; the client wants the file's order.
			std::ranges::stable_sort(hints, std::ranges::less{}, offsetOf);
			return hints;
		} catch (const std::exception& e) {
			std::cerr << "duck_ls: inlay hints failed: " << e.what() << "\n";
			return {};
		}
	}

}
