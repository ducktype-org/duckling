// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "query_type_of_symbol.hpp"

#include <frontend/pst_parser/elements/hierarchy/class_elements/destructor.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/field.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/method.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <frontend/pst_parser/visitors/pst_visitor.hpp>
#include <helios/hout/elements/stmt.hpp>
#include <helios/hout/hout.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios/tsh/deductions.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/utils/main_return_type.hpp>
#include <helios_private/comp_time/comp_time.hpp>
#include <helios_private/hout_creation/definition_generation/default_destructors.hpp>
// @TODO: #2095 Remove with the mock `for` over `List` and `TemporaryRange`.
#include <helios_private/hout_creation/desugaring/for_mock.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <query_framework/standard_query/query_impl.hpp>

#include <utility>

namespace compiler::helios {


	struct IMPLEMENT_QUERY(QueryTypeOfSymbol, QuerySymbolType_Result) {
		class PstVisitor_GetTypeOf final: public pst::PstVisitorPanicky {
			Context& ctx;

			void setFailed() { symbol_type_qresult = query::Failed(); }

			void setTypeOfSymbol(const tsh::SymbolType& type) {
				if (symbol_type_qresult.hasValue())
					CORE_PANIC("Attempted to set type of symbol in visitor a second time.");
				symbol_type_qresult = type;
			}

			void setTypeOfSymbolByAbstractType(const tsh::AbstractType& type) {
				if (symbol_type_qresult.hasValue())
					CORE_PANIC("Attempted to set type of symbol in visitor a second time.");
				symbol_type_qresult = tsh::SymbolType::var(tsh::ValueType<>::direct(type));
			}

			/**
			 * @brief The access of a parameter, a field, a match binding or a `for` iterator. Only
			 * `let` makes it immutable.
			 */
			static tsh::PlaceAccess placeAccessOfLet(const bool is_let) {
				return is_let ? tsh::PlaceAccess::Immutable : tsh::PlaceAccess::Mutable;
			}

			void setSymbolTypeByTypeExpr(
				const pst::AccessLocked<pst::ExprElement> expr, const tsh::PlaceAccess place_access
			) {
				const auto type_ctv = getTypeCTVFromPST(ctx, expr);
				if (type_ctv.hasFailed()) {
					setFailed();
				} else {
					setTypeOfSymbol(
						tsh::deductions::declarationTypeFromProvidedType(
							type_ctv.valueOrThrow().get<tsh::ValueType<>>().value(), place_access
						)
					);
				}
			}

		public:
			PstVisitor_GetTypeOf(Context& ctx): ctx(ctx) {}

			query::QResult<tsh::SymbolType> symbol_type_qresult = query::Failed();

			void visitConst(pst::Access<pst::Const> stmt) final {
				if (stmt->getType().has_value()) {
					setSymbolTypeByTypeExpr(
						stmt->getType().value().unlockIfLocked(ctx)->getExpr(),
						tsh::PlaceAccess::Immutable
					);
				} else if (stmt->getValue().has_value()) {
					auto parsed = ctx.query<QueryHoutOfExpr>(
						{ stmt->getValue().value().unlockIfLocked(ctx)->getExpr() }
					);
					if (parsed->hasFailed()) {
						setFailed();
						return;
					}
					const auto& expr_type = parsed->valueOrThrow()->expression_type;
					setTypeOfSymbol(
						tsh::deductions::declarationTypeFromInitializer(
							expr_type, tsh::PlaceAccess::Immutable
						)
					);
				} else {
					CORE_PANIC(
						"Variable declaration without type or value, this should not parse in the "
						"parser."
					);
				}
			}

			void visitVariable(pst::Access<pst::Variable> stmt) final {
				const auto decl_access
				    = stmt->isConst() ? tsh::PlaceAccess::Immutable : tsh::PlaceAccess::Mutable;
				if (stmt->getType().has_value()) {
					setSymbolTypeByTypeExpr(
						stmt->getType().value().unlockIfLocked(ctx)->getExpr(), decl_access
					);
				} else if (stmt->getValue().has_value()) {
					auto& parsed
					    = ctx.query<QueryHoutOfExpr>(
								 { stmt->getValue().value().unlockIfLocked(ctx)->getExpr() }
						)
					          ->valueOrThrow();

					setTypeOfSymbol(
						tsh::deductions::declarationTypeFromInitializer(
							parsed->expression_type, decl_access
						)
					);
				} else {
					CORE_PANIC(
						"Variable declaration without type or value, this should not parse in the "
						"parser."
					);
				}
			}

			void visitField(pst::Access<pst::Field> field) final {
				setSymbolTypeByTypeExpr(
					field->getType().unlockIfLocked(ctx)->getExpr(), placeAccessOfLet(field->isLet())
				);
			}

			void visitClass(pst::Access<pst::Class>) final {
				setTypeOfSymbolByAbstractType(tsh::getMetaType());
			}

			void visitNamespace(pst::Access<pst::Namespace>) final {
				setTypeOfSymbolByAbstractType(tsh::getNamespaceType());
			}

			void visitImport(pst::Access<pst::Import>) final {
				setTypeOfSymbolByAbstractType(tsh::getImportType());
			}

			void visitParam(pst::Access<pst::Param> param) final {
				setSymbolTypeByTypeExpr(
					param->getType().unlockIfLocked(ctx)->getExpr(), placeAccessOfLet(param->isLet())
				);
			}

			void visitTemplateStmt(pst::Access<pst::TemplateStmt> stmt) final {
				// @TODO: #3177 this now always uses QueryTypeTemplateType,
				// we should probably introduce different kind of types for non-type templtes.

				auto symbol  = ctx.query<QuerySymbolFromPST>({ stmt }).valueOrThrow();
				auto ab_type = ctx.query<tsh::QueryTypeTemplateType>({ .source = symbol });
				setTypeOfSymbolByAbstractType(ab_type);
			}

			/**
			 * @brief Get the type of a match symbol inferred from a binding pattern.
			 * Note that this is called on a parent of an identifier wrapper - an actual pst node
			 * associated with the symbol.
			 */
			void visitBindingPattern(pst::Access<pst::BindingPattern> binding) final {
				// The binding's type is the type constraint of the enclosing flow pattern
				// (`case x : T`). Bindings without a constraint are not supported yet.
				auto flow_parent = binding->getParent();
				CORE_ASSERT(flow_parent.has_value(), "BindingPattern without parent");
				auto flow_opt = flow_parent.value().unlock(ctx).dynamicCast<pst::FlowPattern>();
				if (!flow_opt.has_value()) {
					ctx.log<dia::NotYetImplementedCodeError>(
						"Pattern bindings outside of a flow pattern.", binding->getStablePosition()
					);
					setFailed();
					return;
				}

				auto constraint = flow_opt.value()->getTypeConstraint();
				if (!constraint.has_value()) {
					ctx.log<dia::NotYetImplementedCodeError>(
						"Match pattern bindings without a type constraint (`case x : T`).",
						binding->getStablePosition()
					);
					setFailed();
					return;
				}

				setSymbolTypeByTypeExpr(
					constraint.value().unlockIfLocked(ctx)->getExpr(),
					placeAccessOfLet(binding->isLet())
				);
			}

			/**
			 * @brief Get the type of the iterator symbol inferred from a for loop.
			 * Sets the the iterator's type to the iterable's element type, possibly overridden by
			 * an explicit type annotation if present.
			 */
			void visitForIteration(pst::Access<pst::ForIteration> iteration) final {
				// Get the element type from the iterable.
				auto iterable_pst  = iteration->getIterable().unlockIfLocked(ctx)->getExpr();
				auto iterable_hout = ctx.query<QueryHoutOfExpr>({ iterable_pst });
				if (iterable_hout->hasFailed()) {
					setFailed();
					return;
				}
				tsh::ValueType<> iterable_type
				    = iterable_hout->valueOrThrow()->expression_type.getValueType();

				auto iterable_kind = iterable_type.getType().getKind();
				auto element_type  = [&]() -> base::Optional<tsh::ValueType<>> {
					switch (iterable_kind) {
					case tsh::Kind::StaticArray:
						return iterable_type.getType()
						    .as<tsh::StaticArrayAbstractType>()
						    .getElementType();
					default:
						return {};
					}
				}();
				// @TODO: #2095 Remove with the mock `for` over `List` and `TemporaryRange`.
				if (!element_type.has_value())
					if (auto mock = desugaring::for_mock::getMockIterableInfo(ctx, iterable_type))
						element_type = mock->element_type;
				if (!element_type.has_value()) {
					// We don't log a NYI error here, since it's logged in the
					// `desugaring::desugarFor()`.
					setFailed();
					return;
				}

				// First assume that the iterator is the same as the element type of the array.
				tsh::ValueType<> iter_type = element_type.value();

				// Now look for the explicit type annotation which will potentially override the
				// deduced type.
				if (auto type_holder_opt = iteration->getIteratorType().unlockOptIfLocked(ctx)) {
					if (auto maybe_iter_type_pst
					    = type_holder_opt.value()->getExpr().unlockOptIfLocked(ctx)) {
						// If a type exists we use it.
						auto type_ctv = getTypeCTVFromPST(ctx, maybe_iter_type_pst.value());
						if (type_ctv.hasFailed()) {
							setFailed();
							return;
						}
						iter_type = type_ctv.valueOrThrow().get<tsh::ValueType<>>().value();
					}
				}

				setTypeOfSymbol(tsh::SymbolType(iter_type, placeAccessOfLet(iteration->isLet())));
			}
		};

		static tsh::SymbolType handleFunction(Context& ctx, SymID sym) {
			// @note: this crates false dependency of default parameter expressions
			auto& declaration = ctx.query<QueryDeclOfFun>(sym)->valueOrThrow();
			std::vector<tsh::ValueType<>> param_types{};
			param_types.reserve(declaration.parameters.size());
			for (auto& param: declaration.parameters) param_types.emplace_back(param.type);

			return tsh::SymbolType::let(
				tsh::ValueType<>::direct(ctx.query<tsh::QueryFunctionType>(
					{ .parameter_types = param_types, .result_type = declaration.return_type }
				))
			);
		}

		static auto provide(Context& ctx, QKey key) -> PResult {
			auto symbol_ref = getSymRef(key);

			if (symbol_ref->maybe_pst_data.has_value()) {
				// @note: function are handled in a special way, using QueryDeclOfFun.
				if (isFunctionLike(kind(key))) return handleFunction(ctx, key);

				PstVisitor_GetTypeOf visitor(ctx);
				maybeSymbolPst(key)->unlock(ctx)->acceptVisitor(visitor);

				return visitor.symbol_type_qresult;
			}

			variant_match(symbol_ref->maybe_generated_data.value()) {
				variant_case(defgen::Constructor, ctor) {
					const auto target_type = ctor.type;

					// @TODO: #1328 Properly handle value categories in class constructors.
					// The implicit constructor takes a parameter per field, the default constructor
					// takes none, and the copy constructor takes a single read-only `ref T` source.
					std::vector<tsh::ValueType<>> param_types;
					switch (ctor.kind) {
					case defgen::Constructor::Kind::Implicit: {
						auto fields = target_type.getInterface(ctx)->getFieldsView();
						for (const auto& field: fields) param_types.push_back(field.getType(ctx));
						break;
					}
					case defgen::Constructor::Kind::Default:
						break;
					case defgen::Constructor::Kind::Copy:
						param_types.push_back(
							tsh::ValueType<>::ref(target_type, tsh::ViewAccess::ReadOnly)
						);
						break;
					}

					const auto return_type = tsh::ValueType<>::direct(target_type);

					const auto ctor_abstract_type = ctx.query<tsh::QueryFunctionType>({
						.parameter_types = std::move(param_types),
						.result_type     = return_type,
					});

					return tsh::SymbolType::let(tsh::ValueType<>::direct(ctor_abstract_type));
				}
				variant_case(defgen::Method, method) {
					const auto self_of = [&](const tsh::ViewAccess access) {
						return method.owner_type.isSimple()
						         ? tsh::ValueType<>::direct(method.owner_type)
						         : tsh::ValueType<>::ref(method.owner_type, access);
					};
					const auto read_only_self = self_of(tsh::ViewAccess::ReadOnly);


					// The self parameter and return type depend on the concrete method kind.
					auto [arg_types, return_type]
					    = [&]() -> std::pair<std::vector<tsh::ValueType<>>, tsh::ValueType<>> {
						switch (method.kind) {
						case defgen::Method::Kind::ToString:
							return { { read_only_self },
							         tsh::ValueType<>::direct(tsh::getStringType(ctx)) };
						case defgen::Method::Kind::ToHash:
							return { { read_only_self },
							         tsh::ValueType<>::direct(
										 tsh::getIntegralType(
											 ctx, 64, tsh::IntegralAbstractType::Signedness::Unsigned
										 )
									 ) };
						case defgen::Method::Kind::LengthMethod:
							return { { read_only_self },
							         tsh::ValueType<>::direct(
										 tsh::getIntegralType(
											 ctx, 64, tsh::IntegralAbstractType::Signedness::Signed
										 )
									 ) };
						case defgen::Method::Kind::DefaultDestructor:
							return { { self_of(tsh::ViewAccess::ReadWrite) },
							         tsh::ValueType<>::direct(tsh::getUnitType()) };
						case defgen::Method::Kind::Equal:
						case defgen::Method::Kind::NotEqual:
						case defgen::Method::Kind::Lesser:
						case defgen::Method::Kind::LesserEqual:
						case defgen::Method::Kind::Greater:
						case defgen::Method::Kind::GreaterEqual:
							return { { read_only_self, read_only_self },
							         tsh::ValueType<>::direct(tsh::getBoolType()) };
						}
						CORE_UNREACHABLE();
					}();

					const auto method_abstract_type = ctx.query<tsh::QueryFunctionType>(
						{ .parameter_types = std::move(arg_types), .result_type = return_type }
					);

					return tsh::SymbolType::let(tsh::ValueType<>::direct(method_abstract_type));
				}
				variant_case(defgen::BuiltinOperator, op) {
					return tsh::SymbolType::let(tsh::ValueType<>::direct(op.operator_type));
				}
				variant_case(defgen::BuiltinTemplatedSymbol, builtin) {
					auto [arg_types, return_type]
					    = [&]() -> std::pair<std::vector<tsh::ValueType<>>, tsh::ValueType<>> {
						switch (builtin.kind) {
						case defgen::BuiltinTemplatedSymbol::Kind::MoveIn: {
							const auto ptr_type
							    = tsh::ValueType<>::direct(ctx.query<tsh::QueryPointerType>(
									{ .pointee = builtin.type, .access = tsh::ViewAccess::ReadWrite }
								));
							return {
								{ ptr_type, builtin.type },
								tsh::ValueType<>::direct(tsh::getUnitType()),
							};
						}
						}

						CORE_UNREACHABLE();
					}();

					const auto fn_type = ctx.query<tsh::QueryFunctionType>(
						{ .parameter_types = std::move(arg_types), .result_type = return_type }
					);
					return tsh::SymbolType::let(tsh::ValueType<>::direct(fn_type));
				}
				variant_case(defgen::GeneratedConstant, gen_const) {
					return tsh::SymbolType::let(gen_const.value.getTypeOfStoredValue(ctx));
				}
				variant_case(defgen::Parameter, param) {
					const auto function_type
					    = ctx.query<QueryTypeOfSymbol>({ param.function_symbol })
					          ->valueOrThrow()
					          .getValueType()
					          .getType()
					          .as<tsh::FunctionAbstractType>();
					return tsh::SymbolType::var(
						function_type.getParameterTypes().at(param.parameter_index)
					);
				}
				variant_case(defgen::SelfParameter, param) {
					const auto class_type = classMemberOwner(param.method_symbol);
					const auto method_pst = maybeSymbolPst(param.method_symbol);
					CORE_ASSERT(
						method_pst.has_value(), "`self` belongs to a method written in the source."
					);
					const auto element = method_pst.value().unlock(ctx);

					// Only a `mut fun` and a destructor take a mutable `self`.
					const auto self_access = [&] {
						if (const auto method = element.dynamicCast<pst::Method>())
							return method.value()->isMut() ? tsh::ViewAccess::ReadWrite
							                               : tsh::ViewAccess::ReadOnly;
						if (element.dynamicCast<pst::Destructor>())
							return tsh::ViewAccess::ReadWrite;
						CORE_PANIC("`self` of a method which is neither a `fun` nor a destructor.");
					}();
					return tsh::SymbolType::var(tsh::ValueType<>::ref(class_type, self_access));
				}
				variant_case(defgen::Field, field) {
					// @TODO: #2515 Implement other cases
					switch (field.parent_type.getKind()) {
					case tsh::Kind::Tuple:
						return tsh::SymbolType::var(
							field.parent_type.as<tsh::TupleAbstractType>().getComponents().at(
								field.index
							)
						);
					case tsh::Kind::Slice: {
						if (field.index == 0) {
							const auto slice = field.parent_type.as<tsh::SliceAbstractType>();
							// The pointer of a slice can write only if the slice may.
							auto many_pointer_type = ctx.query<tsh::QueryManyPointerType>(
								{ .pointee = slice.getElementType(), .access = slice.getAccess() }
							);
							return tsh::SymbolType::var(tsh::ValueType<>::direct(many_pointer_type));
						}
						if (field.index == 1) {
							// The length is signed, so it mixes with the (signed) index type
							// without a cast.
							return tsh::SymbolType::var(
								tsh::ValueType<>::direct(
									tsh::getIntegralType(
										ctx, 64, tsh::IntegralAbstractType::Signedness::Signed
									)
								)
							);
						}
						CORE_PANIC("Slice only has fields 0 (element) and 1 (length)");
					}
					default:
						CORE_UNREACHABLE();
					}
				}
				variant_case_novalue(defgen::Module) {
					return tsh::SymbolType::var(tsh::ValueType<>::direct(tsh::getModuleType()));
				}
				variant_case(defgen::GeneratedFunctionVariable, var) { return var.type; }
				variant_case(defgen::ControlFlowLocal, local) { return local.type; }
				variant_case(defgen::ReplEmptyVariable, empty_variable) {
					return ctx.query<QueryTypeOfSymbol>(empty_variable.original_variable)
					    ->valueOrThrow();
				}
				variant_case(defgen::ReplInputWrapper, repl) {
					const auto function_abstract_type = ctx.query<tsh::QueryFunctionType>({
						.parameter_types = {},
						.result_type     = repl.getReturnType(),
					});
					return tsh::SymbolType::let(tsh::ValueType<>::direct(function_abstract_type));
				}
				variant_case_novalue(defgen::ScriptMainWrapper) {
					const auto return_type = requiredMainReturnType(ctx);
					const auto function_abstract_type
					    = ctx.query<tsh::QueryFunctionType>({ .parameter_types = {},
					                                          .result_type     = return_type });
					return tsh::SymbolType::let(tsh::ValueType<>::direct(function_abstract_type));
				}
				variant_default { CORE_PANIC("Unknown generated symbol data type"); }
			}
			CORE_UNREACHABLE();
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTypeOfSymbol);

	base::Optional<SymID> getTypeDestructor(query::Context& ctx, tsh::ValueType<> value_type) {
		return defgen::destructSymForValueType(ctx, value_type);
	}
}
