// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "symbols.hpp"

#include <frontend/module_tree/queries.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/all_class_elements.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/block_expr.hpp>
#include <frontend/pst_parser/elements/hierarchy/lists/selector_list.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/all_statements.hpp>
#include <frontend/pst_parser/visitors/pst_visitor.hpp>
#include <helios/errors/control_flow_leaves_initializer.hpp>
#include <helios/hout/hout.hpp>
#include <helios/hout/visitors.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/tsh/abstract_type.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <helios/utils/hout_walkers.hpp>
#include <helios_private/attributes/backend_dependent.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/definition_generation/default_destructors.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/lookup/interface.hpp>
#include <helios_private/pst_layer/pst_parent.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/generated_symbol_data.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/templates/templates.hpp>
#include <mir/mir_lowering/mir_queries.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/extend_cpp/vector_utils.hpp>

#include <query_framework/standard_query/query_impl.hpp>
#include <string_id/string_id.hpp>

#include <functional>
#include <unordered_set>
#include <vector>

namespace compiler::helios {
	bool implementsQueryCodeOfFun(SymID id) {
		if (not isFunctionLike(kind(id))) return false;

		// Only if implemented in HOUT, then it can be called with code of fun.
		if_opt_some(getSymRef(id)->maybe_builtin_data, builtin_data) {
			return getBuiltinOrigins(builtin_data.builtin).contains(BuiltinOrigin::HOUT);
		}
		return kind(id) != SymbolKind::FunctionDeclaration;
	}

	EmissionPolicy emissionPolicy(SymID id) {
		const auto& sym_ref = getSymRef(id);
		if_opt_some(sym_ref->maybe_builtin_data, builtin_data) {
			// Only if HOUT implements the builtin we want to replicate it.
			return getBuiltinOrigins(builtin_data.builtin).contains(BuiltinOrigin::HOUT)
			         ? EmissionPolicy::Replicated
			         : EmissionPolicy::OwnerOnly;
		}
		if (sym_ref->maybe_pst_data.has_value()) {
			return sym_ref->maybe_template_instance_data.has_value() ? EmissionPolicy::Replicated
			                                                         : EmissionPolicy::OwnerOnly;
		}

		variant_match(sym_ref->maybe_generated_data.value()) {
			variant_case_novalue(
				defgen::BuiltinOperator, defgen::ScriptMainWrapper, defgen::ReplEmptyVariable
			) {
				return EmissionPolicy::OwnerOnly;
			}
			variant_case_novalue(
				defgen::Constructor,
				defgen::Method,
				defgen::Parameter,
				defgen::SelfParameter,
				defgen::Field,
				defgen::GeneratedFunctionVariable,
				defgen::ControlFlowLocal,
				defgen::ReplInputWrapper,
				defgen::GeneratedConstant
			) {
				return EmissionPolicy::Replicated;
			}
			variant_default { CORE_PANIC("Unhandled generated symbol data"); }
		}
		CORE_UNREACHABLE();
	}

	bool isVisibleUnder(SymID id, base::StrID name) {
		return getSymRef(id)->common_data.visible_under == name;
	}

	base::StrID name(SymID id) { return getSymRef(id)->common_data.name; }

	bool isGlobalFun(SymID id) {
		CORE_ASSERT(
			getSymRef(id)->common_data.kind == SymbolKind::FunctionDeclaration
		        || getSymRef(id)->common_data.kind == SymbolKind::Function,
			"Not a function."
		);

		return scopeDepth(scope(id)) == 1;
	}

	// @TODO: #895 Reevaluate this helper when entry points become explicit.
	bool isGlobalMain(SymID id) {
		const SymbolKind symbol_kind = kind(id);

		if (symbol_kind != SymbolKind::Function && symbol_kind != SymbolKind::FunctionDeclaration)
			return false;

		return name(id) == "main" && isGlobalFun(id);
	}

	bool isGlobalVar(query::Context& ctx, SymID id) {
		CORE_ASSERT(getSymRef(id)->common_data.kind == SymbolKind::Variable, "Not a variable.");

		// For now if the symbol doesn't have a PST element it is not global,
		// Maybe be not true if we have generated globals in the future.
		if_opt_none(getSymRef(id)->maybePstElement()) return false;

		// We go up the PST until we find a statement that determines whether the variable is global
		// or not.
		return std::invoke(
			[&ctx](this auto self, const pst::Access<pst::LangElement>& el) -> bool {
				switch (el->getElementKind()) {
				// Variables inside Top-level and namespace are global:
				case pst::ElementKind::TopLevel:
				case pst::ElementKind::Namespace:
					return true;

				// Variables inside classes, functions and some statements are not global:
				case pst::ElementKind::Class:
				case pst::ElementKind::Fun:
				case pst::ElementKind::ClassMethod:
				case pst::ElementKind::ClassSpecial:
				case pst::ElementKind::ClassSpecifierBlock:
				case pst::ElementKind::If:
				case pst::ElementKind::While:
				case pst::ElementKind::For:
				case pst::ElementKind::Match:
				case pst::ElementKind::MatchCase:
				case pst::ElementKind::Const:
					return false;

				case pst::ElementKind::ExprElement:
					if (el.dynamicCast<pst::expr::BlockExpr>().has_value()) return false;
					[[fallthrough]];

				// For other elements we go up the PST tree:
				case pst::ElementKind::CodeBlock:
				case pst::ElementKind::CodeBlockOrStmt:
				case pst::ElementKind::Variable:
				case pst::ElementKind::Expand:
				case pst::ElementKind::StmtSpecifier:
				case pst::ElementKind::SpecifierBlock:
				case pst::ElementKind::Block:
				case pst::ElementKind::ExprHolder:
				case pst::ElementKind::ExprStmt:
				case pst::ElementKind::ForIteration:
				case pst::ElementKind::RoundGroupExpr:
				case pst::ElementKind::ArrayLiteralList:
				case pst::ElementKind::CallList:
				case pst::ElementKind::CallArgument:
				case pst::ElementKind::Action:
				case pst::ElementKind::FlowPattern:
				case pst::ElementKind::BindingPattern:
				case pst::ElementKind::IdentifierWrapper: {
					auto pst_parent = getPSTElementParent(ctx, el);

					CORE_ASSERT(
						pst_parent.isLangElement(),
						"Non TopLevel elements should always have a pst or an expand parent"
					);
					return self(pst_parent.getAsLangElement().unlock(ctx));
				}
				default:
					ctx.log<dia::NotYetImplementedCodeError>(
						base::strConcat(
							"Global variable detection is not implemented for variables inside "
							"elements of kind: ",
							el->elementType()
						),
						el->getStablePosition()
					);
					query::throwFailed();
					CORE_UNREACHABLE();
				}
			},
			getSymRef(id)->maybePstElement().value().unlock(ctx)
		);
	}

	base::Optional<BuiltinKind> isBuiltin(SymID id) {
		return getSymRef(id)->maybe_builtin_data.map([](const BuiltinData& data) {
			return data.builtin;
		});
	}

	SymbolKind kind(SymID id) { return getSymRef(id)->common_data.kind; }

	ScopeID scope(SymID id) { return getSymRef(id)->getScope().value(); }

	base::Optional<ScopeID> maybeScope(SymID id) { return getSymRef(id)->getScope(); }

	base::Optional<pst::Access<pst::Stmt>> stmt(query::Context& ctx, SymID id) {
		return getSymRef(id)->stmtCast(ctx);
	}

	base::Optional<pst::AccessLocked<pst::LangElement>> maybeSymbolPst(SymID id) {
		return getSymRef(id)->maybePstElement();
	}

	base::Optional<dia::StablePosition> declaredNamePosition(query::Context& ctx, SymID id) {
		const auto element = maybeSymbolPst(id);
		if (not element) return {};
		const auto unlocked  = element->unlock(ctx);
		const auto statement = unlocked.dynamicCast<pst::Stmt>();
		if (not statement) return unlocked->getStablePosition();
		const auto identifier = (*statement)->getDeclSymbolIdentifier();
		if (not identifier) return unlocked->getStablePosition();
		return identifier->unlock(ctx)->getStablePosition();
	}

	template<typename Attribute>
	bool hasAttribute(SymID id) {
		return std::ranges::any_of(getSymRef(id)->common_data.attributes, [](auto a) {
			return base::holds<Attribute>(a);
		});
	}

#define MAKE_ATTR_INSTANCE(attr) template bool hasAttribute<attr>(SymID id);
	FOR_EACH(MAKE_ATTR_INSTANCE, ATTRIBUTES_LIST)

	template<typename Attribute>
	base::Optional<CRef<Attribute>> getAttribute(SymID id) {
		return getAttrInVector<Attribute>(getSymRef(id)->common_data.attributes);
	}

#define MAKE_GET_ATTR_INSTANCE(attr) \
	template base::Optional<CRef<attr>> getAttribute<attr>(SymID id);
	FOR_EACH(MAKE_GET_ATTR_INSTANCE, ATTRIBUTES_LIST)

	std::string prettyDebugPrint(SymID sym, query::Context& ctx) {
		// Short summary
		// 1. Get the symbol's PST element
		// 2. If the element is a statement get its name
		// 3. Get the parent of the pst element
		// 4. Repeat until we reach the root element
		// 5. Concatenate all names with " -> "
		// 6. Prepend the module name

		std::string                                         out = "";
		base::Optional<pst::AccessLocked<pst::LangElement>> pst = maybeSymbolPst(sym);
		if (not pst) return name(sym).str();

		do {
			if (!pst.value().unlock(ctx)->getParent()) break;
			auto stmt = pst->unlock(ctx).dynamicCast<pst::Stmt>();
			if (!stmt) continue;

			auto name = stmt.value()->getDeclSymbolIdentifier();
			if (!name.has_value()) continue;

			auto id = name->unlock(ctx)->unwrap();

			if (!out.empty())
				out = base::strConcat(id, " -> ", out);
			else
				out = id.str();

			// Get the parent of the current pst element
		} while ((pst = pst.value().unlock(ctx)->getParent()));
		auto module_name = compiler::frontend::moduleName(module(scope(sym)));
		out              = base::strConcat(module_name.str(), " -> ", out);

		return out;
	}

	namespace {
		std::vector<Attribute> attributesFromPSTStatement(
			query::Context& ctx, pst::Access<pst::Stmt> stmt
		) {
			std::vector<Attribute> result;
			for (auto attr_locked: stmt->getAttributes()) {
				auto pst_attr       = attr_locked.unlock(ctx);
				auto pst_attr_value = pst_attr->getName().unlock(ctx);

				if (pst_attr_value->numberOfNames() != 1) {
					ctx.log<dia::PlaceholderError>(
						"Attribute is not supported", pst_attr_value->getStablePosition()
					);
					query::throwFailed();
				}
				auto ident = pst_attr_value->getNameByIndex(0);
				auto name  = ident.unlock(ctx)->unwrap();

				// Pass the attribute argument list (e.g. the "ptr_from_slice" in
				// @builtin("ptr_from_slice")) to the per-attribute parser, empty when there is no
				// `(...)`. Each parser validates and consumes the PST arguments itself.
				base::Optional<pst::AccessLocked<pst::AtrArgList>> args;
				if (pst_attr->hasArgs()) args = pst_attr->getArgs();

				auto attr_opt = attrFromStr(ctx, name, args);
				if_opt_none(attr_opt) {
					ctx.log<dia::PlaceholderError>(
						base::strConcat("Attribute name '", name, "' is not recognized"),
						pst_attr_value->getStablePosition()
					);
					query::throwFailed();
				}

				auto attr = attr_opt.value();

				if (not isValidForStmt(attr, stmt->getStmtKind())) {
					ctx.log<dia::PlaceholderError>(
						"Attribute is not supported on this type of statement.",
						pst_attr_value->getStablePosition()
					);
					query::throwFailed();
				}

				result.emplace_back(attr);
			}

			auto validation_result = validateAttributes(result);
			if (not validation_result.has_value())
				ctx.log<dia::PlaceholderError>(validation_result.error(), stmt->getStablePosition());

			return result;
		}

		/**
		 * @brief Return the class element that the given class member statement is declared in,
		 * or nothing when the statement is not declared inside a class.
		 *
		 * Class members are not necessarily direct children of the class body, since they may be
		 * nested in class specifier blocks (e.g. `pub { ... }`). Those blocks are transparent here,
		 * we only classify the statement, the content of the specifiers is irrelevant.
		 *
		 * @note This has to be consistent with QuerySpecifiersOfSymbol and getScopeKind,
		 * which treat the same elements as transparent.
		 */
		base::Optional<pst::AccessLocked<pst::LangElement>> maybeOwnerClassElement(
			query::Context& ctx, pst::Access<pst::Stmt> stmt
		) {
			return std::invoke(
				[&ctx](
					this auto self, const pst::Access<pst::LangElement>& element
				) -> base::Optional<pst::AccessLocked<pst::LangElement>> {
					auto parent = getPSTElementParent(ctx, element);
					if (!parent.isLangElement()) return {};

					auto parent_element = parent.getAsLangElement().unlock(ctx);
					switch (parent_element->getElementKind()) {
					case pst::ElementKind::Class:
						return parent.getAsLangElement();

					case pst::ElementKind::CodeBlock:
					case pst::ElementKind::CodeBlockOrStmt:
					case pst::ElementKind::ClassSpecifierBlock:
					case pst::ElementKind::SpecifierBlock:
					case pst::ElementKind::Expand:
						return self(parent_element);

					default:
						return {};
					}
				},
				stmt
			);
		}

		/**
		 * @brief The nearest template instance enclosing @p element, found through the nearest
		 * ancestor of @p element that declares a symbol. The walk stops at unbaked templates.
		 */
		base::Optional<SymID> enclosingTemplateInstance(
			query::Context& ctx, const pst::Access<pst::LangElement>& element
		) {
			return std::invoke(
				[&ctx](
					this auto self, const pst::Access<pst::LangElement>& current
				) -> base::Optional<SymID> {
					auto parent = getPSTElementParent(ctx, current);
					if (!parent.isLangElement()) return {};

					auto parent_element = parent.getAsLangElement().unlock(ctx);
					switch (parent_element->getElementKind()) {
					case pst::ElementKind::Fun:
					case pst::ElementKind::Class:
					case pst::ElementKind::Namespace:
					case pst::ElementKind::ClassMethod:
					case pst::ElementKind::ClassSpecial: {
						const auto parent_symbol
					        = ctx.query<QuerySymbolFromPST>(parent.getAsLangElement());
						if (parent_symbol.hasFailed()) return {};

						const auto  parent_sym = parent_symbol.valueOrPanic();
						const auto& parent_data
					        = getSymRef(parent_sym)->maybe_template_instance_data;
						if (not parent_data.has_value()) return {};
						if (parent_data->maybe_unbaked_template_symbol.has_value())
							return parent_sym;
						return parent_data->maybe_enclosing_instance;
					}

					case pst::ElementKind::TemplateStmt:
						return {};

					default:
						return self(parent_element);
					}
				},
				element
			);
		}

		/**
		 * @brief The template instance data of the symbols declared in @p element that are not
		 * template instances themselves.
		 */
		base::Optional<TemplateInstanceData> inheritedTemplateInstanceData(
			query::Context& ctx, const pst::Access<pst::LangElement>& element
		) {
			auto enclosing = enclosingTemplateInstance(ctx, element);
			if (not enclosing.has_value()) return {};
			return TemplateInstanceData{ .maybe_enclosing_instance = enclosing };
		}

		/**
		 * @brief Logs that a `using`/`import` form parses but is not compiled yet.
		 */
		void logSelectorNotSupported(
			query::Context& ctx, pst::Access<pst::Selector> selector, std::string_view what
		) {
			ctx.log<dia::NotYetImplementedCodeError>(
				base::strConcat(what, " is not supported yet."), selector->getStablePosition()
			);
		}

		/**
		 * @brief The selector list of a `using`/`import` statement.
		 */
		pst::AccessLocked<pst::SelectorList> selectorsOf(pst::Access<pst::Stmt> stmt) {
			if (auto using_stmt = stmt.dynamicCast<pst::Using>())
				return using_stmt.value()->getSelectors();
			return stmt.dynamicCast<pst::Import>().value()->getSelectors();
		}

		/**
		 * @brief The selector of a `using`/`import`, logs when the statement has more of them.
		 */
		pst::Access<pst::Selector> firstSelector(
			query::Context& ctx, pst::Access<pst::Stmt> stmt, std::string_view keyword
		) {
			auto first = usingImportSelector(ctx, stmt);
			if (selectorsOf(stmt).unlock(ctx)->size() > 1)
				logSelectorNotSupported(
					ctx, first, base::strConcat("More than one selector in `", keyword, "`")
				);
			return first;
		}

		/**
		 * @brief Return the name, kind and lookup flags of the symbol declared by the given
		 * statement, that is everything about the symbol that depends on the kind of the statement.
		 * It should use a visitor, or only depend on StmtKind and virtual methods.
		 */
		query::QResult<CommonSymbolData> commonSymbolDataFromStatement(
			query::Context& ctx, pst::Access<pst::Stmt> stmt
		) {
			switch (stmt->getStmtKind()) {
			case pst::StmtKind::Fun: {
				auto function = stmt.dynamicCast<pst::Fun>().value();
				return CommonSymbolData{
					.name = function->getName().unlock(ctx)->unwrap(),
					.kind = SymbolKind::Function,
				};
			}
			case pst::StmtKind::FunDecl: {
				auto function = stmt.dynamicCast<pst::FunDecl>().value();
				return CommonSymbolData{
					.name = function->getName().unlock(ctx)->unwrap(),
					.kind = SymbolKind::FunctionDeclaration,
				};
			}
			case pst::StmtKind::Namespace: {
				auto namespace_stmt = stmt.dynamicCast<pst::Namespace>().value();
				return CommonSymbolData{
					.name = namespace_stmt->getName().unlock(ctx)->unwrap(),
					.kind = SymbolKind::Namespace,
				};
			}
			case pst::StmtKind::Const: {
				auto const_stmt = stmt.dynamicCast<pst::Const>().value();
				return CommonSymbolData{
					.name = const_stmt->getName().unlock(ctx)->unwrap(),
					.kind = SymbolKind::Const,
				};
			}
			case pst::StmtKind::Class: {
				auto class_stmt = stmt.dynamicCast<pst::Class>().value();
				return CommonSymbolData{
					.name = class_stmt->getName().unlock(ctx)->unwrap(),
					.kind = SymbolKind::Class,
				};
			}
			case pst::StmtKind::Using: {
				auto selector   = firstSelector(ctx, stmt, "using");
				auto first_name = selector->getNameByIndex(0).unlock(ctx)->unwrap();
				auto last_name
				    = selector->getNameByIndex(selector->numberOfNames() - 1).unlock(ctx)->unwrap();

				switch (selector->getTailKind()) {
				case pst::SelectorTail::Star:
					if (selector->numberOfHides() > 0)
						logSelectorNotSupported(ctx, selector, "`hides` in `using`");
					return CommonSymbolData{
						.name
						= base::StrID(base::strConcat("<WILDCARD USING> ", first_name).c_str()),
						.kind = SymbolKind::Using,
					};
				case pst::SelectorTail::As:
					// `using a.b as c;` gives `a.b` a new name.
					return CommonSymbolData{
						.name = selector->getAsName().value().unlock(ctx)->unwrap(),
						.kind = SymbolKind::Using,
					};
				case pst::SelectorTail::Nested:
					logSelectorNotSupported(ctx, selector, "A nested selector list in `using`");
					[[fallthrough]];
				case pst::SelectorTail::None:
					return CommonSymbolData{
						.name = last_name,
						.kind = SymbolKind::Using,
					};
				}
				CORE_PANIC("Unhandled selector tail kind");
			}
			case pst::StmtKind::Variable: {
				auto variable = stmt.dynamicCast<pst::Variable>().value();
				return CommonSymbolData{
					.name = variable->getName().unlock(ctx)->unwrap(),
					.kind = SymbolKind::Variable,
				};
			}
			case pst::StmtKind::Import: {
				// @TODO: #2791 finish this, note that this may require bigger refactor to unify the
				// logic with other similar constructs (e.g. usings), and because imports may
				// introduce multiple names now. We could extend wildcard machinery to keep the
				// general assumption of one-stmt=one-symbol while handling the above.
				auto selector = firstSelector(ctx, stmt, "import");
				auto last_name
				    = selector->getNameByIndex(selector->numberOfNames() - 1).unlock(ctx)->unwrap();

				switch (selector->getTailKind()) {
				case pst::SelectorTail::None:
				case pst::SelectorTail::As:
					return CommonSymbolData{
						.name = selector->getDeclaredName().value().unlock(ctx)->unwrap(),
						.kind = SymbolKind::Import,
					};
				case pst::SelectorTail::Star:
					// import a.b.c.*;
					if (selector->numberOfHides() > 0)
						logSelectorNotSupported(ctx, selector, "`hides` in `import`");
					return CommonSymbolData{
						.name = last_name,
						.kind = SymbolKind::Import,
					};
				case pst::SelectorTail::Nested:
					// import a.b.c.{...};
					logSelectorNotSupported(ctx, selector, "A nested selector list in `import`");
					return CommonSymbolData{
						.name = last_name,
						.kind = SymbolKind::Import,
					};
				}
				CORE_PANIC("Unhandled selector tail kind");
			}
			case pst::StmtKind::Method: {
				auto method = stmt.dynamicCast<pst::Method>().value();
				return CommonSymbolData{
					.name = method->getName().unlock(ctx)->unwrap(),
					.kind = SymbolKind::Method,
				};
			}
			case pst::StmtKind::Field: {
				auto field = stmt.dynamicCast<pst::Field>().value();
				return CommonSymbolData{
					.name      = field->getName().unlock(ctx)->unwrap(),
					.kind      = SymbolKind::Field,
					.dependent = true,
				};
			}
			case pst::StmtKind::Constructor: {
				auto constructor = stmt.dynamicCast<pst::Constructor>().value();
				return CommonSymbolData{
					.name = constructor->getIdentifier()
					          ? constructor->getIdentifier()->unlock(ctx)->unwrap()
					          : base::StrID("create"),
					.kind = SymbolKind::Constructor,
				};
			}
			case pst::StmtKind::CopyConstructor: {
				return CommonSymbolData{
					.name = lang_def::keywordToStr(lang_def::Keyword::Copy),
					.kind = SymbolKind::Constructor,
				};
			}
			case pst::StmtKind::Destructor: {
				return CommonSymbolData{
					.name = base::StrID("destroy"),
					.kind = SymbolKind::Destructor,
				};
			}
			case pst::StmtKind::CodeDecl: {
				// CodeDecl include things like named ifs, whiles, fors and code blocks.
				// Note that this function should only be called if the statement creates a symbol,
				// so we can assume that it is only named ones.
				return CommonSymbolData{
					.name = stmt->getDeclSymbolIdentifier()->unlock(ctx)->unwrap(),
					.kind = SymbolKind::NamedCodeElement,
				};
			}
			case pst::StmtKind::TemplateStmt: {
				auto template_decl   = stmt.dynamicCast<pst::TemplateStmt>().value();
				auto inner_statement = template_decl->getInnerStatement().unlock(ctx);

				auto inner_statement_kind = inner_statement->getStmtKind();
				if (inner_statement_kind != pst::StmtKind::Fun
				    && inner_statement_kind != pst::StmtKind::FunDecl
				    && inner_statement_kind != pst::StmtKind::Class
				    && inner_statement_kind != pst::StmtKind::Namespace
				    && inner_statement_kind != pst::StmtKind::Const) {
					ctx.log<dia::NotYetImplementedCodeError>(
						"Templates are only supported for functions, classes, namespaces and "
						"consts",
						template_decl->getStablePosition()
					);
					return query::Failed();
				}

				return CommonSymbolData{
					.name = template_decl->getDeclSymbolIdentifier()->unlock(ctx)->unwrap(),
					.kind = SymbolKind::Template,
				};
			}
			default:
				break;
			}
			[[maybe_unused]] auto stmt_ptr = &*stmt;
			CORE_PANIC(
				base::strConcat(
					"commonSymbolDataFromStatement bad symbol kind, stmt: ", typeid(*stmt_ptr).name()
				)
			);
		}

		/**
		 * @brief SymbolData Factory.
		 * Make symbols from PST statements.
		 *
		 * @param scope
		 * @param stmt
		 * @return Ref<SymbolData>
		 */
		query::QResult<SymbolData> makeSymbolFromStatement(
			query::Context& ctx, ScopeID scope, pst::Access<pst::Stmt> stmt
		) {
			UNPACK_QRESULT_MOVE(CommonSymbolData common =, commonSymbolDataFromStatement(ctx, stmt));
			common.attributes = attributesFromPSTStatement(ctx, stmt);
			if (not std::ranges::any_of(common.attributes, &disablesLookup))
				common.visible_under = common.name;

			SymbolData data{
				.common_data = std::move(common),
				.maybe_pst_data
				= PstSymbolData{ .scope = scope, .pst_element_hash = stmt->getHash() },
			};

			if_opt_some(getAttrInVector<attributes::Builtin>(data.common_data.attributes), builtin) {
				data.maybe_builtin_data = BuiltinData{ builtin->builtin };
			}

			if_opt_some(stmt.dynamicCast<pst::TemplateStmt>(), template_stmt) {
				UNPACK_QRESULT_MOVE(
					const CommonSymbolData inner =,
					commonSymbolDataFromStatement(
						ctx, template_stmt->getInnerStatement().unlock(ctx)
					)
				);
				data.maybe_template_declaration_data
				    = TemplateDeclarationData{ .inner_kind = inner.kind };
			}

			if (isClassMember(data.common_data.kind)) {
				auto owner_class_element = maybeOwnerClassElement(ctx, stmt);
				if_opt_none(owner_class_element) {
					ctx.log<dia::PlaceholderError>(
						"Class member declared outside of a class.", stmt->getStablePosition()
					);
					return query::Failed();
				}

				data.maybe_type_member_data = TypeMemberData{ ctx.query<tsh::QueryClassType>(
					ctx.query<QuerySymbolFromPST>(owner_class_element.value()).valueOrThrow()
				) };
			}

			const auto instance = templates::getTemplateInstanceData(ctx, stmt);
			if (instance.has_value()) {
				data.maybe_template_instance_data = TemplateInstanceData{
					.maybe_unbaked_template_symbol = instance->unbaked_template_symbol,
					.template_arguments_symbols    = instance->template_arguments_symbols,
					.maybe_enclosing_instance      = enclosingTemplateInstance(
						ctx, getPSTElementParent(ctx, stmt).getAsLangElement().unlock(ctx)
					),
				};
				data.common_data.visible_under = data.common_data.kind == SymbolKind::Class
				                                   ? base::Optional{ base::StrID("Self") }
				                                   : base::Optional<base::StrID>{};
			} else {
				data.maybe_template_instance_data = inheritedTemplateInstanceData(ctx, stmt);
			}
			return data;
		}

		class PstVisitor_GetSymbolOfNonStmt final: public pst::PstVisitorPanicky {
			query::Context& ctx;
			ScopeID         scope;

		public:
			PstVisitor_GetSymbolOfNonStmt(query::Context& ctx, ScopeID scope):
				  ctx(ctx),
				  scope(scope) {}

			base::Optional<SymbolData> out = {};

			void visitParam(pst::Access<pst::Param> param) override {
				out = {
					.common_data = {
						.name = param->getName().unlock(ctx)->unwrap(),
						.kind = SymbolKind::Parameter,
					},
					.maybe_pst_data = PstSymbolData{ .scope = scope, .pst_element_hash = param->getHash() },
					.maybe_template_instance_data = inheritedTemplateInstanceData(ctx, param),
				};
			}

			void visitForIteration(pst::Access<pst::ForIteration> for_iter) override {
				out = {
					.common_data = {
						.name = for_iter->getIteratorIdentifier().unlock(ctx)->unwrap(),
						.kind = SymbolKind::Variable,
					},
					.maybe_pst_data = PstSymbolData{ .scope = scope, .pst_element_hash = for_iter->getHash() },
					.maybe_template_instance_data = inheritedTemplateInstanceData(ctx, for_iter),
				};
			}

			void visitBindingPattern(pst::Access<pst::BindingPattern> binding_pattern) override {
				out = {
					.common_data = {
						.name = binding_pattern->getName().unlock(ctx)->unwrap(),
						.kind = SymbolKind::Variable,
					},
					.maybe_pst_data = PstSymbolData{ .scope = scope, .pst_element_hash = binding_pattern->getHash() },
					.maybe_template_instance_data = inheritedTemplateInstanceData(ctx, binding_pattern),
				};
			}
		};

		/**
		 * @brief SymbolData Factory,
		 * Make symbols from PST elements other then statements.
		 * @future in the future this function should be merged with makeSymbolFromStatement.
		 */
		SymbolData makeSymbolFromPSTElement(
			ScopeID scope, pst::Access<pst::LangElement> element, query::Context& ctx
		) {
			PstVisitor_GetSymbolOfNonStmt visitor(ctx, scope);
			element->acceptVisitor(visitor);
			CORE_ASSERT(visitor.out.has_value(), "PST element does not declare a symbol.");
			visitor.out->common_data.visible_under = visitor.out->common_data.name;
			return visitor.out.value();
		}
	}

	pst::Access<pst::Selector> usingImportSelector(query::Context& ctx, pst::Access<pst::Stmt> stmt) {
		auto selectors = selectorsOf(stmt).unlock(ctx);
		if (selectors->size() == 0) query::throwFailed();
		return (*selectors->begin()).unlock(ctx);
	}

	struct IMPLEMENT_QUERY(QuerySymbolFromPST, query::QResult<SymbolData>) {
		/**
		 * @brief Return the scope, that symbol created from given PST element
		 * Should be in.
		 * @note This has to be consistent with QuerySymbolsInScope
		 */
		static ScopeID getPSTElementParentScope(
			query::Context& ctx, pst::Access<pst::LangElement> element
		) {
			// Note: This has to be consistent with QuerySymbolsInScope logic.
			// @TODO: #2397 maybe move it into a single place

			auto parent = getPSTElementParent(ctx, element);

			// We should never hit an element without PST parent here,
			// since it would be a non-expand root element (i.e. TopLevel element), and those don't
			// have symbols.
			CORE_ASSERT(
				parent.isLangElement(),
				"PST element without LangElement parent in QuerySymbolFromPST"
			);
			return ctx.query<QueryPrimaryCodeScopeFor>(parent.getAsLangElement());
		}

		static auto provide(Context& ctx, QKey key) -> PResult {
			auto element = key.element.unlock(ctx);
			auto scope   = getPSTElementParentScope(ctx, element);
			if (auto stmt = element.dynamicCast<pst::Stmt>())
				return PResult{ makeSymbolFromStatement(ctx, scope, stmt.value()).valueOrThrow() };
			else
				return PResult{ makeSymbolFromPSTElement(scope, element, ctx) };
		}

		QUERY_AUTO_CACHE_CONSTRUCT_BY_LAMBDA([](CRef<query::QResult<SymbolData>> presult) -> QResult {
			if (presult->hasFailed())
				return query::Failed();
			else
				return SymID{ &presult->valueOrPanic() };
		})

	private:
		/**
		 * @brief This is a helper function for getAllHeliosSymbols.
		 * Use only inside that function (and only for debug/test purposes)!
		 */
		static std::vector<SymID> getAllCachedSymbols() {
			// This implementation is fragile, adjust if needed.

			std::vector<SymID> out;

			for (auto& [key, cache_entry]: cache) {
				if (cache_entry.data.hasFailed()) continue;

				out.emplace_back(SymID{ &cache_entry.data.valueOrPanic() });
			}
			return out;
		}

		// for getAllCachedSymbols:
		friend std::vector<SymID> compiler::helios::getAllHeliosSymbols();
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QuerySymbolFromPST);

	struct IMPLEMENT_QUERY(QueryConstValueOf, query::QResult<ctv::CompileTimeValue>) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			CORE_ASSERT(kind(key) == SymbolKind::Const, "SymID is not a Const");

			// Get the const's data

			if (const auto const_data
			    = getSymRef(key)->getGeneratedDataOpt<defgen::GeneratedConstant>()) {
				return const_data.value()->value;
			}

			CORE_ASSERT(getSymRef(key)->isPstImplemented(), "Unexpected const symbol data.");
			const auto pst
			    = maybeSymbolPst(key).value().unlock(ctx).dynamicCast<pst::Const>().value();
			// The parser accepts `const x: T;`, but a const needs a value.
			const auto value_holder = pst->getValue();
			if (!value_holder.has_value()) {
				ctx.log<ConstWithoutValueError>(pst->getStablePosition());
				return query::Failed();
			}

			const auto type = ctx.query<QueryTypeOfSymbol>(key)->valueOrThrow().getValueType();

			// Get the coerced HOUT expression
			const auto hout_qresult = getHoutOfExprWithExpectedType(
				ctx,
				value_holder.value().unlock(ctx)->getExpr(),
				type,
				pst->getName().unlock(ctx)->getStablePosition()
			);
			if (hout_qresult.hasFailed()) return query::Failed();
			refuseControlFlowLeavingInitializer(
				ctx, *hout_qresult.valueOrThrow(), "a const initializer"
			);

			// Evaluate the HOUT expression at compile-time
			auto ctv
			    = ctx.query<QueryEvaluateHOUTExpression>({ hout_qresult.valueOrThrow().ref() });
			if (ctv.hasFailed()) return query::Failed();
			return ctv.valueOrThrow();
		}

		QUERY_AUTO_CACHE_COPY
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryConstValueOf);

	struct IMPLEMENT_QUERY(QuerySpecifiersOfSymbol, QuerySpecifiersOfSymbol_Result) {
		// @TODO: #1321 do not unlock whole elements, checking the type of the parent would be enough

		/**
		 * @brief Check if the ancestors of PST element `el` match the provided kinds in order,
		 * and return the ancestor if they do.
		 */
		template<typename... Kinds>
		static base::Optional<pst::Access<pst::LangElement>> getAncestor(
			query::Context& ctx, pst::Access<pst::LangElement> el, Kinds... kinds
		) {
			return getAncestorImpl(ctx, el, kinds...);
		}

		// Base case: no more kinds to check → success
		static base::Optional<pst::Access<pst::LangElement>> getAncestorImpl(
			query::Context&, pst::Access<pst::LangElement> el
		) {
			return el;
		}

		// Recursive case: check current kind, then move up
		template<typename... Rest>
		static base::Optional<pst::Access<pst::LangElement>> getAncestorImpl(
			query::Context&               ctx,
			pst::Access<pst::LangElement> el,
			pst::ElementKind              expected,
			Rest... rest
		) {
			if (auto parent = el->getParent()) {
				auto parent_el = parent.value().unlock(ctx);
				if (parent_el->getElementKind() == expected)
					return getAncestorImpl(ctx, parent_el, rest...);
			}
			return {};
		}

		static auto provide(Context& ctx, QKey key) -> PResult {
			std::vector<pst::AccessLocked<pst::StmtSpecifier>> specifiers;
			if (!getSymRef(key)->isPstImplemented()) {
				// Generated symbols have no specifiers (for now)
				return {};
			}

			auto pst_element = getSymRef(key)->maybePstElement().value().unlock(ctx);

			// SpecifierBlock only has a "CodeBlock" child, which can has "Stmt" children.
			//
			// The Class situation is a bit more complicated
			// @TODO: #1535 Fix/figure out class handling
			// Might be deprecated by merging the two cases (?) #2961
			while (true) {
				if (auto as_stmt = pst_element.dynamicCast<pst::Stmt>()) {
					// Can swap to append range when g++ 15 is more commonly available
					auto to_add = as_stmt.value()->getSpecifiers();
					specifiers.insert(
						specifiers.end(),
						std::make_move_iterator(to_add.begin()),
						std::make_move_iterator(to_add.end())
					);
				}
				// We go up through: CodeBlock -> SpecifierBlock or CodeBlock -> Namespace.
				// (unlocking each of the ancestors only once)
				auto code_block = getAncestor(ctx, pst_element, pst::ElementKind::CodeBlock);
				if_opt_none(code_block) break;

				auto code_block_parent = code_block.value()->getParent();
				if_opt_none(code_block_parent) break;

				pst_element      = code_block_parent.value().unlock(ctx);
				auto parent_kind = pst_element->getElementKind();
				if (parent_kind != pst::ElementKind::SpecifierBlock
				    && parent_kind != pst::ElementKind::Namespace)
					break;
			}

			return specifiers;
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QuerySpecifiersOfSymbol);

	namespace defgen {
		base::Bit256 KeyFor_QueryGeneratedSymbol::queryUnstablePerfectHash() const {
			return hashing::justHash<hashing::SHA256>(
				std::hash<base::StrID>()(name),
				generatedSymbolUnstablePerfectHash(generated_symbol_data)
			);
		}

		struct IMPLEMENT_QUERY(QueryGeneratedSymbol, SymbolData) {
			static auto provide(Context&, const QKey& key) -> PResult {
				return SymbolData::makeGeneratedSymbolData(key.name, key.generated_symbol_data);
			}

			QUERY_AUTO_CACHE_CONSTRUCT_FROM_CREF_IGNORE_CONSTRUCTIBILITY_CHECK

		private:
			/**
			 * @brief This is a helper function for getAllHeliosSymbols.
			 * Use only inside that function (and only for debug/test purposes)!
			 */
			static std::vector<SymID> getAllCachedSymbols() {
				// This implementation is fragile, adjust if needed.

				std::vector<SymID> out;

				for (auto& [key, cache_entry]: cache)
					out.emplace_back(QResult{ &cache_entry.data });
				return out;
			}

			// for getAllCachedSymbols:
			friend std::vector<SymID> compiler::helios::getAllHeliosSymbols();
		};

		QUERY_IMPLEMENTATION_BOILERPLATE(QueryGeneratedSymbol);
	}

	struct IMPLEMENT_QUERY(QueryDirectUsedSymbols, query::QResult<UsedSymbols>) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			CORE_ASSERT(
				isFunctionLike(kind(key)) || kind(key) == SymbolKind::Const
			        || kind(key) == SymbolKind::Variable || isStaticField(ctx, key),
				"Invalid call, this function can only be called with functions and globals."
			);

			mir::MIRUsedSymbols mir_used_symbols;
			if (implementsQueryCodeOfFun(key))
				mir_used_symbols = mir::getMIRUsedSymbolsByFunction(ctx, key);
			else if (hasAttribute<attributes::BackendDependent>(key))
				mir_used_symbols.used_functions = getBackendDependentImplementations(ctx, key);
			else if (
				kind(key) == SymbolKind::Const || kind(key) == SymbolKind::Variable
			    || isStaticField(ctx, key)
			)
				mir_used_symbols = mir::getMIRUsedSymbolsByGlobal(ctx, key);

			return UsedSymbols{
				.used_functions = std::move(mir_used_symbols.used_functions),
				.used_globals   = std::move(mir_used_symbols.used_globals),
			};
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryDirectUsedSymbols);

	struct IMPLEMENT_QUERY(QueryTransitiveUsedSymbols, query::QResult<UsedSymbols>) {
		static auto provide(Context& ctx, QKey key) -> PResult {
			std::vector<SymID>        worklist;
			std::unordered_set<SymID> visited_symbols;
			std::vector<SymID>        all_functions;
			std::vector<SymID>        all_globals;

			worklist.push_back(key);  // Insert root function/global symID
			visited_symbols.insert(key);

			while (!worklist.empty()) {
				SymID current_sym = worklist.back();
				worklist.pop_back();

				const auto& direct_used_symbols
				    = ctx.query<QueryDirectUsedSymbols>(current_sym)->valueOrThrow();

				for (const SymID& dependency: direct_used_symbols.used_functions) {
					if (visited_symbols.insert(dependency).second) {
						all_functions.push_back(dependency);
						worklist.push_back(dependency);
					}
				}

				for (const SymID& dependency: direct_used_symbols.used_globals) {
					if (visited_symbols.insert(dependency).second) {
						all_globals.push_back(dependency);
						worklist.push_back(dependency);
					}
				}
			}

			return UsedSymbols{
				.used_functions = std::move(all_functions),
				.used_globals   = std::move(all_globals),
			};
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTransitiveUsedSymbols);

	std::vector<SymID> getAllHeliosSymbols() {
		// this implementation is fragile, adjust if needed

		PANIC_IF_NOT_TEST();

		CORE_ASSERT(
			!query::Context::areWeInsideQuery(), "getAllHeliosSymbols called from within query!"
		);

		auto pst_symbols = ImplementationOf_QuerySymbolFromPST::getAllCachedSymbols();
		auto generated_symbols
		    = defgen::ImplementationOf_QueryGeneratedSymbol::getAllCachedSymbols();

		std::vector<SymID> output;
		output.reserve(pst_symbols.size() + generated_symbols.size());

		output.insert(output.end(), pst_symbols.begin(), pst_symbols.end());
		output.insert(output.end(), generated_symbols.begin(), generated_symbols.end());

		return output;
	}
}
