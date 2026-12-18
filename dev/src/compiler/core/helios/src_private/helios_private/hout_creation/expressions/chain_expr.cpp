// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file chain_expr.cpp
 * @author Wojciech Rzepliński
 */

#include "chain_expr.hpp"

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/all_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/call.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/keyword_literal.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/code_block.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/expr_element.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/hout/origin.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/symbols/symbol_abi.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>
#include <helios/utils/get_expr_symid.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/hout_creation/definition_generation/class_constructors.hpp>
#include <helios_private/hout_creation/expressions/coercions/coercions.hpp>
#include <helios_private/hout_creation/expressions/function_calls/call_processing.hpp>
#include <helios_private/hout_creation/expressions/function_calls/square_call_processing.hpp>
#include <helios_private/hout_creation/expressions/hout_of_subexpr.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/lookup/errors.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/lookup/lookup_result.hpp>
#include <helios_private/pst_layer/unlock_or_fail.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>
#include <helios_private/templates/templates.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/pointers/box.hpp>
#include <base/pointers/ref.hpp>
#include <base/str/str_utils.hpp>
#include <base/types/ints.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/query_result.hpp>

#include <functional>
#include <ranges>

namespace compiler::helios::code {

	namespace {

		/**
		 * @brief Bakes a template with the arguments of a square call, as in `List[i64]`.
		 *
		 * Each argument is evaluated at compile time, after a coercion to the type of its template
		 * parameter.
		 *
		 * @param template_sym_id The template symbol being baked.
		 * @param square_call The `[...]` call holding the template arguments.
		 * @return The symbol of the baked template.
		 */
		query::QResult<SymID> bakeTemplate(
			query::Context&              query_ctx,
			SymID                        template_sym_id,
			pst::Access<pst::expr::Call> square_call
		) {
			CORE_ASSERT(
				kind(template_sym_id) == SymbolKind::Template,
				"bakeTemplate called on a non-template symbol"
			);

			templates::TemplateBakeKey key{
				.template_sym_id    = template_sym_id,
				.template_arguments = {},
			};

			auto template_signature_qr
			    = templates::getTemplateDeclarationSignature(query_ctx, template_sym_id);
			if (template_signature_qr.hasFailed()) return query::Failed();
			const auto& template_signature = template_signature_qr.valueOrPanic();

			auto argument_list = square_call->getArgs().unlock(query_ctx);

			if (template_signature.parameters.size() != argument_list->size()) {
				query_ctx.log<dia::PlaceholderError>(
					"argument count does not match template parameter count",
					square_call->getStablePosition()
				);
				return query::Failed();
			}

			for (const auto& [arg, parameter]:
			     std::views::zip(*argument_list, template_signature.parameters)) {
				auto arg_unlocked = arg.unlock(query_ctx);
				if (arg_unlocked->isNamedArg()) {
					query_ctx.log<dia::NotYetImplementedCodeError>(
						"Named template arguments are not yet supported.",
						arg_unlocked->getStablePosition()
					);
					return query::Failed();
				}

				auto arg_expr_result = subExprFromPST(
					query_ctx,
					unlockOrFail(query_ctx, arg_unlocked->getArg().unlock(query_ctx)->getExpr())
				);

				if (arg_expr_result.hasFailed()) return query::Failed();
				auto arg_expr = std::move(arg_expr_result).valueOrPanic();
				UNPACK_QRESULT_MOVE(
					auto coerced_arg_expr =,
					coercions::coerceFromBox(
						query_ctx,
						std::move(arg_expr),
						parameter.type,
						arg_unlocked->getStablePosition()
					)
				);

				auto ctv = query_ctx.query<QueryEvaluateHOUTExpression>({ coerced_arg_expr.ref() });

				if (ctv.hasFailed()) return query::Failed();
				auto ctv_value = std::move(ctv).valueOrPanic();

				key.template_arguments.emplace_back(std::move(ctv_value));
			}

			auto resulting_symbol
			    = query_ctx.query<helios::templates::QueryBakeTemplateSymID>({ key });

			if (resulting_symbol.hasFailed()) return query::Failed();
			return resulting_symbol.valueOrPanic();
		}
	}

	/**
	 * @brief A builtin or a non-default ABI function is used as a value.
	 */
	class FunctionRefBuiltinError final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "type_check",
			         .name          = "function_ref_builtin" };
		}

	public:
		FunctionRefBuiltinError(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}
	};

	/**
	 * @brief This error message is used when there are both function symbols and non-function valid
	 * symbols found during the lookup (like function and class constructor with the same name).
	 */
	class CallInvalidCallablesError final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "type_check",
			         .name          = "call_invalid_callables" };
		}

	public:
		class InvalidCallableReferenceDocs final: public dia::MessageBase {
			dia::Metadata getMetadata() const final {
				return { .template_type = "message",
				         .type          = "docs",
				         .family        = "expressions",
				         .name          = "invalid_callable_reference" };
			}

		public:
			InvalidCallableReferenceDocs(): MessageBase() {}
		};

		class CandidateNote final: public dia::MessageWithCodeFragmentAndCause {
			dia::Metadata getMetadata() const final {
				return { .template_type = "message",
				         .type          = "note",
				         .family        = "type_check",
				         .name          = "callable_candidate" };
			}

		public:
			CandidateNote(dia::StablePosition source_position):
				  MessageWithCodeFragmentAndCause(source_position) {}
		};

		/**
		 * @brief Names a candidate that has no PST element (it was created by the compiler), so
		 * there is no code to show for it.
		 */
		class CandidateWithoutSourceNote final: public dia::MessageBase {
			[[nodiscard]] dia::Metadata getMetadata() const final {
				return { .template_type = "message",
				         .type          = "note",
				         .family        = "type_check",
				         .name          = "callable_candidate_without_source" };
			}

		public:
			CandidateWithoutSourceNote(std::string candidate_name): MessageBase() {
				addArgument<dia::TextArgument>("candidate_name", std::move(candidate_name));
			}
		};

		CallInvalidCallablesError(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {
			addAttachedMessage(makeBox<InvalidCallableReferenceDocs>());
		}
	};

	namespace {

		/**
		 * @brief The type named by @p expr: the type of a type literal, of an identifier of a
		 * class or held by a constant of the meta type. Empty for any other expression.
		 */
		query::QResult<base::Optional<tsh::ValueType<>>> getTypeFromExpr(
			query::Context& ctx, CRef<Expr> expr
		) {
			if_opt_some(expr.dynamicCast<LiteralTypeExpr>(), type_literal) {
				return base::Optional(type_literal->value_type);
			}
			auto symbol = getIdentifierExprSymID(expr);
			if_opt_none(symbol) return base::Optional<tsh::ValueType<>>();
			if (kind(symbol.value()) == SymbolKind::Class) {
				return base::Optional(
					tsh::ValueType<>::direct(ctx.query<tsh::QueryClassType>({ symbol.value() }))
				);
			}
			if (kind(symbol.value()) != SymbolKind::Const
			    or expr->expression_type.getType().getKind() != tsh::Kind::Meta)
				return base::Optional<tsh::ValueType<>>();

			UNPACK_QRESULT_MOVE(auto value =, ctx.query<QueryConstValueOf>(symbol.value()));
			auto type = value.get<tsh::ValueType<>>();
			CORE_ASSERT(type.has_value(), "A constant of the meta type does not hold a type.");
			return base::Optional(type.value());
		}

		/**
		 * @brief Whether @p symbol is called by an overload resolution: a function, a method or a
		 * function template, whose template arguments are deduced from the call.
		 */
		bool isValidForOverloadResolution(SymID symbol) {
			if (kind(symbol) == SymbolKind::Template) return templates::isFunctionTemplate(symbol);
			return isFunctionLike(kind(symbol));
		}

		/**
		 * @brief Whether @p symbol, found by the lookup of a name called with `()`, is kept as a
		 * candidate of the call.
		 *
		 * Unlike @ref isValidForOverloadResolution, which accepts only what an overload resolution
		 * calls, it also keeps a class, called through its constructor, and values, whose type
		 * decides later whether they can be called. Namespaces, modules and templates without
		 * parameters are dropped.
		 */
		bool isCallCandidate(SymID symbol) {
			switch (kind(symbol)) {
			case SymbolKind::Template:
				return templates::isFunctionTemplate(symbol);
			case SymbolKind::Function:
			case SymbolKind::FunctionDeclaration:
			case SymbolKind::Method:
			case SymbolKind::Class:
			case SymbolKind::Variable:
			case SymbolKind::Parameter:
			case SymbolKind::Const:
			case SymbolKind::Field:
				return true;
			default:
				return false;
			}
		}

		/**
		 * @brief Logs that the name at @p position stands for any of the @p symbols.
		 */
		void logAmbiguousSymbols(
			query::Context& ctx, const std::vector<SymID>& symbols, dia::StablePosition position
		) {
			auto msg = makeBox<ShadowedVariableLookupError>(position);
			for (const SymID symbol: symbols) {
				if_opt_some(getSymRef(symbol)->maybePstElement(), pst_elem) {
					msg->addAttachedMessage(
						makeBox<ShadowingDeclarationNote>(pst_elem.unlock(ctx)->getStablePosition())
					);
				}
			}
			ctx.log(std::move(msg));
		}

		/**
		 * @brief Checks that @p expr, the value a chain ends with, can be used as a value.
		 *
		 * Every expression is valid except an identifier of a function that cannot be referenced:
		 * a builtin or a function with a non-default ABI.
		 *
		 * @return @p expr when it is valid, a failure with an error logged at @p element otherwise.
		 */
		query::QResult<Box<Expr>> checkValueIsValid(
			query::Context& ctx, Box<Expr> expr, pst::Access<pst::LangElement> element
		) {
			auto symbol = getIdentifierExprSymID(expr.ref());
			if (not symbol.has_value()) return expr;
			if (kind(symbol.value()) != SymbolKind::Function
			    and kind(symbol.value()) != SymbolKind::FunctionDeclaration)
				return expr;

			if (isBuiltin(symbol.value()).has_value()
			    or not base::holds<DefaultAbi>(
					ctx.query<QuerySymbolABI>(symbol.value())->valueOrThrow()
				)) {
				ctx.log<FunctionRefBuiltinError>(element->getStablePosition());
				return query::Failed();
			}
			return expr;
		}

		/**
		 * @brief The `self` of the method the code in @p scope is written in, needed by the
		 * instance member @p member named at @p element.
		 */
		query::QResult<Box<Expr>> implicitSelf(
			query::Context& ctx, ScopeID scope, SymID member, pst::Access<pst::LangElement> element
		) {
			auto h_interface = HInterface::ofScopeWithParents(scope);
			UNPACK_QRESULT_CREF(
				CRef<LookupResult> found = &, h_interface.lookup(ctx, base::StrID("self"))
			);
			if (found->isEmpty()) {
				ctx.log<dia::PlaceholderError>(
					base::strConcat(
						"`", name(member), "` is an instance member, but there is no `self` here."
					),
					element->getStablePosition()
				);
				return query::Failed();
			}
			if (not found->isSingle()) {
				ctx.log<dia::PlaceholderError>(
					"Multiple candidates for `self` argument found which should be impossible.",
					element->getStablePosition()
				);
				return query::Failed();
			}
			return Box<Expr>(makeBox<IdentifierExpr>(ctx, generatedOrigin(), found->uniqueLeaf()));
		}

		/**
		 * @brief Attaches to @p error a note at the declared name of each of @p candidates, or at
		 * its whole PST element when it has no declared name. A candidate without a PST element
		 * gets a note with its name only.
		 */
		void attachCandidateNotes(
			query::Context& ctx, dia::MessageBase& error, const std::vector<SymID>& candidates
		) {
			for (const auto& candidate: candidates) {
				auto position = declaredNamePosition(ctx, candidate);
				if (not position.has_value()) {
					position = maybeSymbolPst(candidate).map([&](const auto& candidate_pst) {
						return candidate_pst.unlock(ctx)->getStablePosition();
					});
				}
				if (position.has_value()) {
					error.addAttachedMessage(
						makeBox<CallInvalidCallablesError::CandidateNote>(position.value())
					);
				} else {
					error.addAttachedMessage(
						makeBox<CallInvalidCallablesError::CandidateWithoutSourceNote>(
							name(candidate).str()
						)
					);
				}
			}
		}

		/**
		 * @brief Logs that the call at @p element found @p candidates which cannot be called
		 * together, with a note at the declaration of each.
		 */
		void logInvalidCallables(
			query::Context&               ctx,
			const std::vector<SymID>&     candidates,
			pst::Access<pst::LangElement> element
		) {
			auto error = makeBox<CallInvalidCallablesError>(element->getStablePosition());
			attachCandidateNotes(ctx, *error, candidates);
			ctx.log(std::move(error));
		}

		/**
		 * @brief Logs that the call at @p element found only @p found, none of which can be
		 * called, with a note at the declaration of each.
		 */
		void logNotCallables(
			query::Context&               ctx,
			const std::vector<SymID>&     found,
			pst::Access<pst::LangElement> element
		) {
			const auto first_kind  = kind(found.front());
			const auto symbol_name = name(found.front());
			const bool same_kind   = std::ranges::all_of(found, [&](SymID symbol) {
				return kind(symbol) == first_kind;
			});

			auto header = base::strConcat("`", symbol_name, "` cannot be called.");
			if (same_kind) {
				switch (first_kind) {
				case SymbolKind::Namespace:
					header = base::strConcat("Namespace `", symbol_name, "` cannot be called.");
					break;
				case SymbolKind::Module:
					header = base::strConcat("Module `", symbol_name, "` cannot be called.");
					break;
				case SymbolKind::Template:
					header = base::strConcat(
						"Template `",
						symbol_name,
						"` cannot be called before it is given its parameters, like `",
						symbol_name,
						"[...](...)`."
					);
					break;
				default:
					break;
				}
			}

			auto error
			    = makeBox<dia::PlaceholderError>(std::move(header), element->getStablePosition());
			attachCandidateNotes(ctx, *error, found);
			ctx.log(std::move(error));
		}

		/**
		 * @brief Keeps the expressions from the chain in a vector. From this vector we will create
		 * SequenceExpr.
		 *
		 * In `foo().Namespace.value` the chain will hold vector like ["foo()", "value"], since
		 * Namespace doesn't create any side-effect during the expression evaluation.
		 */
		class Chain final {
		public:
			query::Context& ctx;
			const ScopeID   scope;

			Chain(query::Context& ctx, ScopeID scope): ctx(ctx), scope(scope) {}

			/**
			 * @brief Keeps @p expr as evaluated before the result of the chain. Types and
			 * identifiers have no effect when evaluated, so they are dropped.
			 */
			void addResult(Box<Expr> expr) {
				const auto is_discardable = [](CRef<Expr> discarded) {
					return discarded.dynamicCast<LiteralTypeExpr>().has_value()
					    or getIdentifierExprSymID(discarded).has_value();
				};
				if (not is_discardable(expr.ref())) results.push_back(std::move(expr));
			}

			/**
			 * @brief The whole chain @p whole, its result being @p last.
			 */
			Box<Expr> finish(Box<Expr> last, pst::Access<pst::LangElement> whole) && {
				if (results.empty()) return last;
				results.push_back(std::move(last));
				return makeBox<SequenceExpr>(ctx, pstOrigin(whole), std::move(results));
			}

		private:
			std::vector<Box<Expr>> results{};
		};

		/**
		 * @brief A lookup of a name, not performed yet. Used as a State in the chain processing,
		 * to be performed on top of some expression. We need this as a separate state so we
		 * can change the parameters of a lookup depending on what is the future chain elements.
		 * For example: "a.b" is PendingLookup[name="b", interface(of a), stop_when_found = true].
		 * Then we see the next chain element like "a.b()" and we can perform a lookup, but with a
		 * different lookup parameters (stop_when_found = false).
		 */
		struct PendingLookup final {
			HInterface                 interface;
			base::StrID                name;
			AdditionalLookupParameters params;
			LookupErrorArgs            error_args;
		};

		/**
		 * @brief The lookup of @p name accessed on @p receiver.
		 *
		 * A direct type, written as a type, a class name or a constant holding it, looks into
		 * its static members, a namespace or a module into its contents
		 * and any other value into the members of its type. The not-found error names what was
		 * searched. Fails for a type that is not direct and for a template without parameters.
		 *
		 * @param chain The chain being constructed, giving the scope the lookup is written in.
		 * @param receiver The expression the name is accessed on, the `a` of `a.b`.
		 * @param name The accessed name, the `b` of `a.b`, where a not-found error is reported.
		 */
		query::QResult<PendingLookup> prepareLookupForExpr(
			Chain& chain, CRef<Expr> receiver, pst::Access<pst::IdentifierWrapper> name
		) {
			auto&      ctx        = chain.ctx;
			const auto position   = name->getStablePosition();
			auto       not_member = [position](std::string owner, std::string_view member_kind) {
				return LookupErrorArgs{
					position,
					[owner = std::move(owner), member_kind](
						query::Context&     log_ctx,
						dia::StablePosition error_position,
						base::StrID         missing
					) {
						log_ctx.log<dia::PlaceholderError>(
							base::strConcat(owner, " has no ", member_kind, " `", missing, "`."),
							error_position
						);
					}
				};
			};

			UNPACK_QRESULT_MOVE(auto named_type =, getTypeFromExpr(ctx, receiver));
			if_opt_some(named_type, value_type) {
				auto type_name = value_type.sourceTypeName(ctx);
				if (value_type.getRefKind() != tsh::ReferenceKind::Direct) {
					ctx.log<dia::PlaceholderError>(
						base::strConcat(
							"Type `",
							type_name,
							"` is a reference type, only a direct type has static members."
						),
						position
					);
					return query::Failed();
				}
				return PendingLookup{
					.interface = HInterface::ofTypeMeta(value_type.getType()),
					.name      = name->unwrap(),
					.params    = { .accessing_scope = chain.scope },
					.error_args
					= not_member(base::strConcat("Type `", type_name, "`"), "static member"),
				};
			}

			if_opt_some(getIdentifierExprSymID(receiver), symbol) {
				auto symbol_name = helios::name(symbol);
				switch (kind(symbol)) {
				case SymbolKind::Namespace:
					return PendingLookup{
						.interface = HInterface::ofNamespace(symbol),
						.name      = name->unwrap(),
						.params    = { .accessing_scope = chain.scope },
						.error_args
						= not_member(base::strConcat("Namespace `", symbol_name, "`"), "member"),
					};
				case SymbolKind::Module:
					return PendingLookup{
						.interface = HInterface::ofModule(symbol),
						.name      = name->unwrap(),
						.params    = { .accessing_scope = chain.scope },
						.error_args
						= not_member(base::strConcat("Module `", symbol_name, "`"), "member"),
					};
				case SymbolKind::Template:
					ctx.log<dia::PlaceholderError>(
						base::strConcat(
							"Template `",
							symbol_name,
							"` has no members, give it its parameters first, like `",
							symbol_name,
							"[...]`."
						),
						position
					);
					return query::Failed();
				default:
					break;
				}
			}

			// @TODO: #1472 Handle dynamic field/method names, a.k.a. access operator overloads.
			// Ex.: obj.a fails to look up 'a', but it can still call obj.selectDynamic("a").
			auto type_name = receiver->expression_type.getValueType().sourceTypeName(ctx);
			return PendingLookup{
				.interface = HInterface::ofTypeInstance(receiver->expression_type.getType()),
				.name      = name->unwrap(),
				.params    = { .accessing_scope = chain.scope },
				.error_args
				= not_member(base::strConcat("Value of type `", type_name, "`"), "member"),
			};
		}

		/**
		 * @brief The expression of @p path merged with the current @p receiver expression.
		 *
		 * A receiver that is not part of the expression is cut off to @p chain, to be evaluated
		 * before it.
		 *
		 * @param chain The chain being constructed, receiving the cut off receiver.
		 * @param receiver The expression the lookup of @p path was done on, empty for a lookup
		 *                 in the scope. Without it, an instance member uses the implicit `self`.
		 * @param path The path found by the lookup, from the first symbol under @p receiver to
		 *             the found symbol.
		 * @param element The looked-up name, the origin of the expression and the place of
		 *                errors.
		 */
		query::QResult<Box<Expr>> constructExprFromPath(
			Chain&                        chain,
			base::Optional<Box<Expr>>     receiver,
			const LookupPath&             path,
			pst::Access<pst::LangElement> element
		) {
			auto&      ctx    = chain.ctx;
			const auto root   = path.symbols.front();
			const auto origin = receiver.has_value()
			                      ? pstOriginOrdered(receiver.value()->origin, element)
			                      : pstOrigin(element);

			// We don't need a receiver.
			if (not isInstanceMember(ctx, root)) {
				if (receiver.has_value()) chain.addResult(std::move(receiver.value()));
				return path.asExpression(ctx, origin, element, {});
			}

			// We need the receiver, but we don't have one.
			if_opt_none(receiver) {
				UNPACK_QRESULT_MOVE(auto self_expr =, implicitSelf(ctx, chain.scope, root, element));
				auto self_interface
				    = self_expr->expression_type.getValueType().getType().getInterface(ctx);
				if (not self_interface->getElementBySym(root).has_value()) {
					ctx.log<dia::PlaceholderError>(
						"No such field found in the interface of prefix expression.",
						element->getStablePosition()
					);
					return query::Failed();
				}

				receiver = std::move(self_expr);
			}

			return path.asExpression(ctx, origin, element, std::move(receiver));
		}

		/**
		 * @brief The call @p call of the functions or methods at the ends of the @p candidates
		 * paths, found by a lookup on @p receiver, or in the scope of @p chain when there is no
		 * receiver.
		 *
		 * Methods are called on the object their paths lead through (@see constructExprFromPath),
		 * which is @p receiver, or the implicit `self`, when they are found directly. All the
		 * methods have to be found through the same object. A receiver that is not needed for the
		 * call is cut off to @p chain, to be evaluated before it.
		 */
		query::QResult<Box<Expr>> callFunctions(
			Chain&                               chain,
			base::Optional<Box<Expr>>            receiver,
			const std::vector<CRef<LookupPath>>& candidates,
			pst::Access<pst::LangElement>        element,
			pst::Access<pst::expr::Call>         call
		) {
			auto& ctx    = chain.ctx;
			auto  leaves = candidates
			             | std::views::transform([](CRef<LookupPath> path) { return path->leaf(); })
			             | std::ranges::to<std::vector>();

			const auto object_of = [](CRef<LookupPath> path) {
				return path->symbols | std::views::take(path->symbols.size() - 1);
			};
			const LookupPath object_path{ .symbols = object_of(candidates.front())
				                                   | std::ranges::to<std::vector>() };
			const bool same_object = std::ranges::all_of(candidates, [&](CRef<LookupPath> path) {
				return std::ranges::equal(object_of(path), object_path.symbols);
			});
			if (not same_object) {
				logInvalidCallables(ctx, leaves, element);
				return query::Failed();
			}

			if (not object_path.symbols.empty()) {
				UNPACK_QRESULT_MOVE(
					auto object =,
					constructExprFromPath(chain, std::move(receiver), object_path, element)
				);
				return processMethodCall(ctx, leaves, element, call, std::move(object));
			}

			if (receiver.has_value()) {
				auto interface = receiver.value()->expression_type.getType().getInterface(ctx);
				const bool all_receiver_methods = std::ranges::all_of(leaves, [&](SymID symbol) {
					auto member = interface->getElementBySym(symbol);
					return member.has_value() and member.value()->isMethod();
				});
				if (all_receiver_methods) {
					return processMethodCall(
						ctx, leaves, element, call, std::move(receiver.value())
					);
				}
			}

			const bool all_without_self = std::ranges::all_of(leaves, [&](SymID symbol) {
				return kind(symbol) == SymbolKind::Function
				    or kind(symbol) == SymbolKind::FunctionDeclaration
				    or kind(symbol) == SymbolKind::Template or isStaticMethod(ctx, symbol);
			});
			if (receiver.has_value()) chain.addResult(std::move(receiver.value()));
			if (all_without_self) return processFunctionCall(ctx, leaves, element, call);

			const bool all_methods = std::ranges::all_of(leaves, [&](SymID symbol) {
				return kind(symbol) == SymbolKind::Method and isInstanceMember(ctx, symbol);
			});
			if (not all_methods) {
				logInvalidCallables(ctx, leaves, element);
				return query::Failed();
			}

			// @TODO: #2135 handle ambiguity in class scopes
			UNPACK_QRESULT_MOVE(
				auto self_expr =, implicitSelf(ctx, chain.scope, leaves.front(), call)
			);
			auto self_interface = self_expr->expression_type.getType().getInterface(ctx);
			auto own_methods    = leaves | std::views::filter([&](SymID symbol) {
								   return self_interface->getElementBySym(symbol).has_value();
								  })
			                    | std::ranges::to<std::vector>();
			return processMethodCall(ctx, own_methods, element, call, std::move(self_expr));
		}

		/**
		 * @brief The round call @p call of the expression @p callee, made by @p element.
		 *
		 * A type of a class, written as a type, a class name or a constant holding it, calls
		 * its constructor, an identifier of a function calls
		 * it directly and any other value is called through its `()` operator or its function
		 * type.
		 */
		query::QResult<Box<Expr>> callExprDirectly(
			Chain&                        chain,
			Box<Expr>                     callee,
			pst::Access<pst::LangElement> element,
			pst::Access<pst::expr::Call>  call
		) {
			auto& ctx = chain.ctx;
			UNPACK_QRESULT_MOVE(auto named_type =, getTypeFromExpr(ctx, callee.ref()));
			if_opt_some(named_type, value_type) {
				auto type = value_type.getType();
				if (value_type.getRefKind() != tsh::ReferenceKind::Direct
				    or type.getKind() != tsh::Kind::Class) {
					ctx.log<dia::PlaceholderError>(
						"A type cannot be called. Explicit conversions use the `as` operator.",
						call->getStablePosition(),
						"Write `value as Type` instead of `Type(value)`."
					);
					return query::Failed();
				}

				UNPACK_QRESULT_CREF(
					auto& ctor =,
					ctx.query<defgen::QueryImplicitClassConstructor>(
						{ type.as<tsh::ClassAbstractType>() }
					)
				);

				return processFunctionCall(
					ctx, { ctor.declaration->original_symbol }, element, call
				);
			}

			// This is just a normal function call.
			auto symbol = getIdentifierExprSymID(callee.ref());
			if (symbol.has_value() and isValidForOverloadResolution(symbol.value())) {
				const auto path = LookupPath::ofSymbol(symbol.value());
				return callFunctions(chain, {}, { &path }, element, call);
			}

			UNPACK_QRESULT_MOVE(
				const auto candidates =,
				findBracketOperatorCandidates(ctx, callee.ref(), base::StrID("()"), call)
			);
			if (not candidates.empty())
				return processBracketOperatorCall(ctx, candidates, call, std::move(callee));

			auto whole_call_origin = pstOriginOrdered(callee->origin, call);
			return processIndirectCall(ctx, std::move(callee), whole_call_origin, call);
		}

		/**
		 * @brief The state of a chain after some of its elements: an expression and a pending
		 * lookup, which is still to be performed and applied on top of the expression to get the
		 * final expression.
		 *
		 * An access `<expr>.ident` becomes `State{ <expr>, Lookup{ "ident", stop_when_found } }`.
		 * The lookup is not performed yet, because what follows decides how it is done:
		 * - when the chain ends after `<expr>.ident`, @ref evaluate performs the pending lookup,
		 *   stopping at the nearest level where the name is found, and builds the expression,
		 * - when `<expr>.ident` is called, as in `<expr>.ident()`, @ref evaluateCall turns off
		 *   `stop_when_found` and performs the full lookup, so all the overloads are found.
		 *
		 * At the start of the chain there is no expression and the lookup is in the scope. After
		 * a call there is only the expression.
		 */
		class State final {
			/**
			 * @brief The expression of the chain so far, empty at the start of the chain.
			 */
			base::MBox<Expr> expr;

			/**
			 * @brief The lookup still to be applied on @ref expr, or in the scope when @ref expr is
			 * empty. Empty after a call.
			 */
			base::Optional<PendingLookup> lookup;

			/**
			 * @brief The last PST element of the state: the looked-up name, or the element that
			 * made @ref expr.
			 */
			pst::Access<pst::LangElement> element;

			State(
				base::MBox<Expr>              expr,
				base::Optional<PendingLookup> lookup,
				pst::Access<pst::LangElement> element
			):
				  expr(std::move(expr)),
				  lookup(std::move(lookup)),
				  element(element) {}

		public:
			static State ofExpr(Box<Expr> expr, pst::Access<pst::LangElement> element) {
				return { std::move(expr), {}, element };
			}

			static State ofLookup(
				base::MBox<Expr> expr, PendingLookup lookup, pst::Access<pst::LangElement> element
			) {
				return { std::move(expr), std::move(lookup), element };
			}

			/**
			 * @brief The PST element the state ends with: the looked-up name, or the element that
			 * made the expression.
			 */
			[[nodiscard]] pst::Access<pst::LangElement> getElement() const { return element; }

			/**
			 * @brief The value of the state: the expression with the lookup applied on it.
			 *
			 * The lookup has to find a single symbol. An expression that is not needed for the
			 * found symbol, like the `foo()` of `foo().Namespace`, is cut off to @p chain.
			 */
			query::QResult<Box<Expr>> evaluate(Chain& chain) && {
				auto& ctx = chain.ctx;
				if_opt_none(lookup) {
					return checkValueIsValid(ctx, std::move(expr).toOptBox().value(), element);
				}

				UNPACK_QRESULT_MOVE(
					CRef<LookupPath> path =,
					lookup->interface.lookupExpectSingle(
						lookup->error_args, ctx, lookup->name, lookup->params
					)
				);
				UNPACK_QRESULT_MOVE(
					auto result =,
					constructExprFromPath(chain, std::move(expr).toOptBox(), *path, element)
				);
				return checkValueIsValid(ctx, std::move(result), element);
			}

			/**
			 * @brief The round call @p call of the state.
			 *
			 * The lookup searches all the levels and keeps what may be called. Functions are
			 * called by an overload resolution, methods with the expression of the state, or the
			 * implicit `self`, as their receiver, a type by its constructor and a value through its
			 * `()` operator or its function type.
			 */
			query::QResult<Box<Expr>> evaluateCall(
				Chain& chain, pst::Access<pst::expr::Call> call
			) && {
				auto& ctx = chain.ctx;

				// If there is no lookup then we just call the expression directly.
				if_opt_none(lookup) {
					return callExprDirectly(
						chain, std::move(expr).toOptBox().value(), element, call
					);
				}

				// We fix the lookup parameters and use them.
				lookup->params.stop_when_found = false;
				UNPACK_QRESULT_CREF(
					const LookupResult& found =,
					lookup->interface.lookup(ctx, lookup->name, lookup->params)
				);

				// When nothing is found, a call without a receiver logs the error of a function
				// call, and a call on a receiver the error saying what was searched.
				if (found.isEmpty() and not found.hasInaccessible()) {
					if (not expr.toOpt().has_value())
						return processFunctionCall(ctx, {}, element, call);
					lookup->error_args.log_not_found(
						ctx, lookup->error_args.error_position, lookup->name
					);
					return query::Failed();
				}

				// We filter out the candidates that are not candidates like module or namespace.
				std::vector<CRef<LookupPath>> candidates;
				for (const auto& path: found.paths)
					if (isCallCandidate(path.leaf())) candidates.emplace_back(&path);

				// We found something but it's filtered out as not callable.
				if (candidates.empty()) {
					if (not found.paths.empty())
						logNotCallables(ctx, found.leaves(), element);
					else
						logInaccessibleSymbols(ctx, lookup->error_args.error_position, found);
					return query::Failed();
				}

				// We found exactly one value and it's not a function but a value.
				if (candidates.size() == 1
				    and not isValidForOverloadResolution(candidates.front()->leaf())) {
					UNPACK_QRESULT_MOVE(
						auto callee =,
						constructExprFromPath(
							chain, std::move(expr).toOptBox(), *candidates.front(), element
						)
					);
					return callExprDirectly(chain, std::move(callee), element, call);
				}

				return callFunctions(chain, std::move(expr).toOptBox(), candidates, element, call);
			}

			/**
			 * @brief The square call @p call of the state: the bake of a template, like
			 * `List[i64]`, or the indexing of a value. The logic is temporary.
			 */
			query::QResult<Box<Expr>> evaluateSquareCall(
				Chain& chain, pst::Access<pst::expr::Call> call
			) && {
				auto& ctx = chain.ctx;
				if_opt_none(lookup) {
					UNPACK_QRESULT_MOVE(auto callee =, std::move(*this).evaluate(chain));
					return processSquareCall(ctx, std::move(callee), call);
				}

				lookup->params.stop_when_found = false;
				UNPACK_QRESULT_CREF(
					const LookupResult& found =,
					lookup->interface.lookup(ctx, lookup->name, lookup->params)
				);
				const auto position = lookup->error_args.error_position;
				if (found.isEmpty()) {
					if (found.hasInaccessible())
						logInaccessibleSymbols(ctx, position, found);
					else
						lookup->error_args.log_not_found(ctx, position, lookup->name);
					return query::Failed();
				}

				const auto first_template = std::ranges::find_if(found.paths, [](const auto& path) {
					return kind(path.leaf()) == SymbolKind::Template;
				});
				const bool bakes          = first_template != found.paths.end();
				const auto chosen_index
				    = bakes ? std::ranges::distance(found.paths.begin(), first_template) : 0;

				const auto level = found.levelOf(base::safeIntConv<usize>(chosen_index));
				if (level.size() > 1) {
					logAmbiguousSymbols(
						ctx,
						level | std::views::transform(&LookupPath::leaf)
					        | std::ranges::to<std::vector>(),
						position
					);
					return query::Failed();
				}

				if (bakes)
					return std::move(*this).evaluateBake(chain, first_template->leaf(), call);

				UNPACK_QRESULT_MOVE(
					auto callee =,
					constructExprFromPath(
						chain, std::move(expr).toOptBox(), found.paths.front(), element
					)
				);
				UNPACK_QRESULT_MOVE(
					auto value =, checkValueIsValid(ctx, std::move(callee), element)
				);
				return processSquareCall(ctx, std::move(value), call);
			}

			/**
			 * @brief The template @p template_sym baked with the arguments of the square call
			 * @p call. The expression of the state is not needed and is cut off to @p chain.
			 */
			query::QResult<Box<Expr>> evaluateBake(
				Chain& chain, SymID template_sym, pst::Access<pst::expr::Call> call
			) && {
				auto& ctx = chain.ctx;
				UNPACK_QRESULT_MOVE(auto baked =, bakeTemplate(ctx, template_sym, call));

				auto receiver = std::move(expr).toOptBox();
				auto origin   = receiver.has_value()
				                  ? pstOriginOrdered(receiver.value()->origin, element)
				                  : pstOrigin(element);
				if (receiver.has_value()) chain.addResult(std::move(receiver.value()));
				return exprOfSymbol(ctx, baked, pstOriginOrdered(origin, call), call);
			}
		};

		/**
		 * @brief The state after the first element of a chain: a lookup in the scope for an
		 * identifier, the expression of the element otherwise.
		 */
		query::QResult<State> firstState(Chain& chain, pst::Access<pst::ExprElement> first) {
			auto& ctx = chain.ctx;
			if_opt_some(first.dynamicCast<pst::expr::IdentifierLiteral>(), ident) {
				return State::ofLookup(
					{},
					PendingLookup{
						.interface  = HInterface::ofScopeWithParents(chain.scope),
						.name       = ident->getName().unlock(ctx)->unwrap(),
						.params     = { .accessing_scope = chain.scope },
						.error_args = { ident->getStablePosition() },
					},
					ident
				);
			}
			UNPACK_QRESULT_MOVE(auto expr =, subExprFromPST(ctx, first));
			return State::ofExpr(std::move(expr), first);
		}

		/**
		 * @brief The state after the access @p access: the lookup of its name in what @p state
		 * evaluates to.
		 */
		query::QResult<State> applyAccess(
			Chain& chain, State state, pst::Access<pst::expr::AccessExpr> access
		) {
			auto& ctx = chain.ctx;
			auto  op  = access->getType().unlock(ctx)->unwrap();
			if (op.asNamed() != lang_def::NamedOperator::Period) {
				ctx.log<dia::NotYetImplementedCodeError>(
					base::strConcat(
						"The `", op.value.strView(), "` access operator is not supported yet."
					),
					access->getStablePosition()
				);
				return query::Failed();
			}

			UNPACK_QRESULT_MOVE(auto receiver =, std::move(state).evaluate(chain));
			auto name = access->getName().unlock(ctx);

			UNPACK_QRESULT_MOVE(auto lookup =, prepareLookupForExpr(chain, receiver.ref(), name));
			return State::ofLookup(std::move(receiver), std::move(lookup), access);
		}

		/**
		 * @brief The state after the call @p call of @p state.
		 *
		 * A square call on a template bakes it, like `List[i64]`, any other square call indexes
		 * the value.
		 */
		query::QResult<State> applyCall(
			Chain& chain, State state, pst::Access<pst::expr::Call> call
		) {
			auto& ctx = chain.ctx;
			switch (call->getType()) {
			case lexer::Token::Round: {
				UNPACK_QRESULT_MOVE(auto result =, std::move(state).evaluateCall(chain, call));
				return State::ofExpr(std::move(result), call);
			}
			case lexer::Token::Square: {
				auto callee_element = state.getElement();
				UNPACK_QRESULT_MOVE(auto result =, std::move(state).evaluateSquareCall(chain, call));
				return State::ofExpr(std::move(result), callee_element);
			}
			default:
				ctx.log<dia::NotYetImplementedCodeError>(
					base::strConcat(
						"HOUT call with unsupported bracket type: ",
						static_cast<char>(call->getType())
					),
					call->getStablePosition()
				);
				return query::Failed();
			}
		}

		/**
		 * @brief Constructs the expression of the chain @p whole, made of @p elements, from left
		 * to right.
		 */
		query::QResult<Box<Expr>> constructChain(
			query::Context&                                         ctx,
			pst::Access<pst::LangElement>                           whole,
			const std::vector<pst::AccessLocked<pst::ExprElement>>& elements
		) {
			Chain chain(ctx, ctx.query<QueryPrimaryCodeScopeFor>({ whole }));
			UNPACK_QRESULT_MOVE(State state =, firstState(chain, elements.front().unlock(ctx)));

			for (const auto& locked: elements | std::views::drop(1)) {
				auto element = locked.unlock(ctx);
				if_opt_some(element.dynamicCast<pst::expr::AccessExpr>(), access) {
					UNPACK_QRESULT_MOVE(state =, applyAccess(chain, std::move(state), access));
					continue;
				}
				if_opt_some(element.dynamicCast<pst::expr::Call>(), call) {
					UNPACK_QRESULT_MOVE(state =, applyCall(chain, std::move(state), call));
					continue;
				}
				ctx.log<dia::PlaceholderError>(
					"Expected access or call expression in chain expression",
					element->getStablePosition()
				);
				return query::Failed();
			}

			UNPACK_QRESULT_MOVE(auto last =, std::move(state).evaluate(chain));
			return std::move(chain).finish(std::move(last), whole);
		}
	}

	query::QResult<Box<Expr>> exprOfSymbol(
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
		case SymbolKind::Const:
		case SymbolKind::Class:
			return Box<Expr>(makeBox<IdentifierExpr>(ctx, origin, symbol));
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

	ExprConstructionResult fromChainExpr(
		query::Context& ctx, pst::Access<pst::expr::ChainExpr> expr
	) {
		std::vector<pst::AccessLocked<pst::ExprElement>> elements;
		elements.emplace_back(expr->getAtom());
		std::ranges::copy(expr->getChain(), std::back_inserter(elements));
		return constructChain(ctx, expr, elements);
	}

	query::QResult<Box<code::Expr>> fromIdentifierLiteral(
		query::Context& ctx, pst::Access<pst::expr::IdentifierLiteral> expr
	) {
		std::vector<pst::AccessLocked<pst::ExprElement>> elements;
		elements.emplace_back(expr);
		return constructChain(ctx, expr, elements);
	}
}
