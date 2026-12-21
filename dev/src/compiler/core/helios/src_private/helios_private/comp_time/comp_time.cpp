// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "comp_time.hpp"

#include <ctv/ctv.hpp>
#include <ctv/numeric_value.hpp>
#include <frontend/module_tree/queries.hpp>
#include <frontend/pst_parser/elements/includes/basic.hpp>
#include <helios/attributes/builtins.hpp>
#include <helios/hout/visitors.hpp>
#include <helios/mangler/mangler.hpp>
#include <helios/queries/function_queries.hpp>
#include <helios/queries/global_data_queries.hpp>
#include <helios/queries/queries.hpp>
#include <helios/repl_utils/repl_queries.hpp>
#include <helios/symbols/lang_primitives.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/read_only_view.hpp>
#include <helios/utils/get_expr_symid.hpp>
#include <helios/utils/hout_walker_generic.hpp>
#include <helios_private/comp_time/vm_evaluator.hpp>
#include <helios_private/errors/errors.hpp>
#include <helios_private/hout_creation/expressions/query_hout_of_expr.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>
#include <lir/lir_lowering/lir_unit.hpp>
#include <mir/mir_lowering/mir_unit.hpp>
#include <tsl/queries.hpp>
#include <tsl/type_layout.hpp>

#include <base/str/str_utils.hpp>
#include <base/types/bits_and_bytes.hpp>
#include <base/types/ok_bad.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <cmath>
#include <concepts>
#include <optional>
#include <ranges>
#include <type_traits>
#include <unordered_set>

namespace compiler::helios {
	using namespace ctv;

	struct IMPLEMENT_QUERY(QueryEvaluateHOUTExpression, CompTimeEvalResult) {
		/**
		 * @brief Error indicating that an expression was to complex for a simple tree evaluation.
		 */
		struct CouldNotShortPath {};

		using TreeEvalValue  = std::variant<CompileTimeValue, CouldNotShortPath>;
		using TreeEvalResult = query::QResult<TreeEvalValue>;

		/**
		 * @brief A HOUT visitor for compile-time expression evaluation.
		 */
		struct TreeEvalVisitor final: public code::HoutExprVisitorPanicky {
			query::Context& ctx;
			TreeEvalResult  result;

			TreeEvalVisitor(query::Context& ctx): ctx(ctx) {}

			TreeEvalResult evaluateSubExpr(CRef<code::Expr> expr) {
				expr->acceptVisitor(*this);
				return std::move(result);
			}

			void visitLiteralUnitExpr(const code::LiteralUnitExpr&) final {
				result = CompileTimeValue{ CompileTimeValue::UnitCTV{} };
			}

			void visitLiteralNumericExpr(const code::LiteralNumericExpr& expr) final {
				result = CompileTimeValue{ expr.value };
			}

			void visitLiteralBoolExpr(const code::LiteralBoolExpr& expr) final {
				result = CompileTimeValue{ expr.value };
			}

			void visitLiteralCharExpr(const code::LiteralCharExpr& expr) final {
				result = CompileTimeValue{ expr.value };
			}

			void visitLiteralStringExpr(const code::LiteralStringExpr& expr) final {
				result = CompileTimeValue{ CompileTimeValue::CharSliceValue{ expr.value } };
			}

			void visitLiteralTypeExpr(const code::LiteralTypeExpr& expr) final {
				result = CompileTimeValue{ expr.value_type };
			}

			/**
			 * @brief Short path for the `size_of` / `alignment_of` builtins: evaluate the (single)
			 * type argument and read its layout directly, instead of falling back to VM evaluation.
			 * @return The evaluated result (or a `Failed` error) when the call matched a short-path
			 * builtin, or `std::nullopt` when the call should fall back to VM evaluation.
			 */
			std::optional<TreeEvalResult> tryShortPathCall(const code::CallExpr& expr) {
				const auto callee_sym = getIdentifierExprFunctionID(expr.callee.ref());
				if (!callee_sym.has_value()) return std::nullopt;

				const auto builtin = isBuiltin(callee_sym.value());
				if (!builtin.has_value()
				    || (builtin.value() != BuiltinKind::SizeOf
				        && builtin.value() != BuiltinKind::AlignmentOf))
					return std::nullopt;

				CORE_ASSERT(
					expr.arguments.size() == 1, "size_of / alignment_of expect exactly one argument"
				);

				auto arg_res = evalHoutExpr(ctx, expr.arguments.at(0).ref());
				if (arg_res.hasFailed()) return TreeEvalResult{ query::Failed() };

				const auto  type   = arg_res.valueOrThrow().get<tsh::ValueType<>>().value();
				const auto& layout = ctx.query<tsl::QueryValueTypeLayout>(type)->valueOrThrow();

				const i64 value
				    = (builtin.value() == BuiltinKind::SizeOf)
				        ? base::safeIntConv<i64>(base::bits2bytesRoundUp(layout.getSize()).asInt())
				        : base::safeIntConv<i64>(layout.getAlignment().asInt());

				return TreeEvalResult{ CompileTimeValue{ NumericValue{ value } } };
			}

			void visitCallExpr(const code::CallExpr& expr) final {
				if (auto short_path = tryShortPathCall(expr)) {
					result = std::move(*short_path);
					return;
				}

				result = CouldNotShortPath{};
			}

			/**
			 * @brief Recursively nests a new static array dimension as the innermost element type.
			 *
			 * If not for that sinking `int[2][3]` would be interpreted as a array with three
			 * elements, each of them being a 2 element array. After this function runs, the type is
			 * correctly interpreted as a 2 element array, with each of its element being a 3
			 * element array.
			 *
			 * @return tsh::ValueType<> A new type with the correctly nested dimension.
			 */
			tsh::ValueType<> sinkStaticArrayDimension(
				query::Context& ctx, tsh::ValueType<> base, usize size
			) {
				if (base.getType().getKind() == tsh::Kind::StaticArray) {
					auto static_arr = base.getType().as<tsh::StaticArrayAbstractType>();
					auto inner_type
					    = sinkStaticArrayDimension(ctx, static_arr.getElementType(), size);

					return base.withType(
						tsh::AbstractType(ctx.query<tsh::QueryStaticArrayType>(
							{ .element_type = inner_type, .size = static_arr.getSize() }
						))
					);
				}
				return base.withType(
					tsh::AbstractType(ctx.query<tsh::QueryStaticArrayType>({ .element_type = base,
					                                                         .size = size }))
				);
			}

			/**
			 * @brief Evaluates indexing operations performed on meta types
			 *
			 * This includes:
			 * - For static arrays: constructs a static array type with a fixed size `Int[10]` when
			 * the index is a integral constant.
			 *
			 * @param base_type The meta-type being indexed.
			 * @param index_ctv The evaluated CTV used as the index.
			 * @return A QResult containing the newly constructed ValueType wrapped in a
			 * CTV.
			 */
			auto evaluateTypeIndexing(
				const tsh::ValueType<>& base_type, const ctv::CompileTimeValue& index_ctv
			) -> query::QResult<ctv::CompileTimeValue> {
				auto base_abs = base_type.getType();

				if (base_abs.getKind() == tsh::Kind::TypeTemplate) {
					throw base::NotYetImplemented(
						"Instantiating a type template with the `[]` operator"
					);
				} else {
					// If base is meta and not a type template, then the index should be an integral
					// constant. This expression creates a new static array type.
					auto maybe_size = index_ctv.get<NumericValue>().value();
					CORE_ASSERT(
						maybe_size.isIntegral(),
						"Static array type creation with non-integral size. This should be caught "
						"earlier."
					);
					auto maybe_u64_size = maybe_size.coerceTo<u64>();
					// @TODO: #2754 With flexible literals it should work
					if (!maybe_u64_size.has_value()) {
						ctx.log<dia::PlaceholderError>(
							"Static array size must be a non-negative integral value.", ""
						);
						return query::Failed();
					}
					auto size = static_cast<usize>(maybe_u64_size.value());
					return CompileTimeValue{ sinkStaticArrayDimension(ctx, base_type, size) };
				}
			}

			void visitIndexExpr(const code::IndexExpr& expr) final {
				if (expr.base->expression_type.getType().getKind() != tsh::Kind::Meta) {
					result = CouldNotShortPath{};
					return;
				}

				auto base_res = evalHoutExpr(ctx, expr.base.ref());
				if (base_res.hasFailed()) {
					result = query::Failed();
					return;
				}

				// Index expr on meta is evaluated to a static array type or a list type.
				const auto base_type = base_res.valueOrThrow().get<tsh::ValueType<>>().value();
				auto       index_res = evalHoutExpr(ctx, expr.index.ref());
				if (index_res.hasFailed()) {
					result = query::Failed();
					return;
				}

				auto indexing_res = evaluateTypeIndexing(base_type, index_res.valueOrThrow());
				result            = indexing_res.valueOrThrow();
			}

			void visitIdentifierExpr(const code::IdentifierExpr& expr) final {
				if (kind(expr.symbol) == SymbolKind::Const) {
					// Constant Evaluation.
					auto const_val_result = ctx.query<QueryConstValueOf>({ expr.symbol });
					result                = const_val_result.valueOrThrow();
				} else if (kind(expr.symbol) == SymbolKind::Class) {
					// Special case for type definitions.
					result
					    = tsh::ValueType<>::direct(ctx.query<tsh::QueryClassType>({ expr.symbol }));
				} else {
					result = CouldNotShortPath{};
				}
			}

			void visitBinaryOperatorExpr(const code::BinaryOperatorExpr& expr) final {
				using enum code::BuiltinBinary;
				auto lhs_result = evalHoutExpr(ctx, expr.lhs.ref());
				if (lhs_result.hasFailed()) {
					result = query::Failed();
					return;
				}

				auto rhs_result = evalHoutExpr(ctx, expr.rhs.ref());
				if (rhs_result.hasFailed()) {
					result = query::Failed();
					return;
				}

				const auto& lhs_ctv = lhs_result.valueOrThrow();
				const auto& rhs_ctv = rhs_result.valueOrThrow();

				result = std::visit(
					[&](auto&& lhs, auto&& rhs) -> TreeEvalResult {
						using LhsT = std::decay_t<decltype(lhs)>;
						using RhsT = std::decay_t<decltype(rhs)>;

						// Binary operation on numeric literals.
						if constexpr (
							std::is_same_v<LhsT, NumericValue> && std::is_same_v<RhsT, NumericValue>
						) {
							return std::visit(
								[&](auto&& lhs_val) -> TreeEvalResult {
									using LhsNumT = std::decay_t<decltype(lhs_val)>;

									// @note: We assume both sides of the binary operation have the
									// same types. If types differ, they should be casted with the
									// cast expr beforehand.
									auto maybe_rhs_val = rhs.template get<LhsNumT>();
									if (!maybe_rhs_val.has_value()) {
										CORE_PANIC(
											base::strConcat(
												"Operands on binary expression evaluated at "
												"compile "
												"time are of different type. This should be "
												"prevented by casts.\nLeft side is:",
												lhs.getTypeOfStoredValue(ctx).getType().toString(),
												"\nRight side is: ",
												rhs.getTypeOfStoredValue(ctx).getType().toString()
											)
										);
									}

									LhsNumT rhs_val = maybe_rhs_val.value();

									using ResultT = LhsNumT;
									CompileTimeValue result;
									auto set_bool_result = [&result](const bool bool_result) {
										result = CompileTimeValue{ bool_result };
									};
									auto set_num_result = [&result](const ResultT num_result) {
										result = CompileTimeValue{ NumericValue{ num_result } };
									};

									switch (expr.operation) {
									case IntegerLt:
									case FloatLt:
										set_bool_result(lhs_val < rhs_val);
										break;
									case IntegerLteq:
									case FloatLteq:
										set_bool_result(lhs_val <= rhs_val);
										break;
									case IntegerGt:
									case FloatGt:
										set_bool_result(lhs_val > rhs_val);
										break;
									case IntegerGteq:
									case FloatGteq:
										set_bool_result(lhs_val >= rhs_val);
										break;
									case IntegerEq:
									case FloatEq:
										set_bool_result(lhs_val == rhs_val);
										break;
									case IntegerNeq:
									case FloatNeq:
										set_bool_result(lhs_val != rhs_val);
										break;
									case IntegerAdd:
									case FloatAdd:
										set_num_result(lhs_val + rhs_val);
										break;
									case IntegerSub:
									case FloatSub:
										set_num_result(lhs_val - rhs_val);
										break;
									case IntegerMul:
									case FloatMul:
										set_num_result(lhs_val * rhs_val);
										break;
									case IntegerBitAnd:
										if constexpr (std::is_integral_v<ResultT>)
											set_num_result(static_cast<ResultT>(lhs_val & rhs_val));
										break;
									case IntegerBitOr:
										if constexpr (std::is_integral_v<ResultT>)
											set_num_result(static_cast<ResultT>(lhs_val | rhs_val));
										break;
									case IntegerBitXor:
										if constexpr (std::is_integral_v<ResultT>)
											set_num_result(static_cast<ResultT>(lhs_val ^ rhs_val));
										break;
									case IntegerShl:
										if constexpr (std::is_integral_v<ResultT>) {
											if (rhs_val < 0
									            || static_cast<u64>(rhs_val)
									                   >= sizeof(ResultT) * 8) {
												ctx.log<dia::PlaceholderError>(
													"Invalid shift amount in compile-time "
													"expression evaluation.",
													expr.origin.getStablePosition().value()
												);
												return query::Failed();
											}
											set_num_result(static_cast<ResultT>(lhs_val << rhs_val));
										}
										break;
									case IntegerShr:
										if constexpr (std::is_integral_v<ResultT>) {
											if (rhs_val < 0
									            || static_cast<u64>(rhs_val)
									                   >= sizeof(ResultT) * 8) {
												ctx.log<dia::PlaceholderError>(
													"Invalid shift amount in compile-time "
													"expression evaluation.",
													expr.origin.getStablePosition().value()
												);
												return query::Failed();
											}
											set_num_result(static_cast<ResultT>(lhs_val >> rhs_val));
										}
										break;
									case IntegerDiv:
									case FloatDiv:
										if (rhs_val == 0) {
											ctx.log<dia::PlaceholderError>(
												"Division by zero in compile-time expression "
												"evaluation.",
												expr.origin.getStablePosition().value()
											);
											return query::Failed();
										}
										set_num_result(lhs_val / rhs_val);
										break;
									case IntegerMod:
									case FloatMod:
										if (rhs_val == 0) {
											ctx.log<dia::PlaceholderError>(
												"Modulo by zero in compile-time expression "
												"evaluation.",
												expr.origin.getStablePosition().value()
											);
											return query::Failed();
										}
										if constexpr (std::is_integral_v<ResultT>)
											set_num_result(lhs_val % rhs_val);
										else
											set_num_result(std::fmod(lhs_val, rhs_val));
										break;
									default:
										return CouldNotShortPath{};
									}

									return result;
								},
								lhs.getStorage()
							);
						} else if constexpr (std::is_same_v<LhsT, bool> && std::is_same_v<RhsT, bool>) {
							using enum code::BuiltinBinary;
							switch (expr.operation) {
							case BooleanAnd:
								return CompileTimeValue{ lhs && rhs };
							case BooleanOr:
								return CompileTimeValue{ lhs || rhs };
							case IntegerEq:
								return CompileTimeValue{ lhs == rhs };
							case IntegerNeq:
								return CompileTimeValue{ lhs != rhs };
							default:
								return CouldNotShortPath{};
							}
						} else if constexpr (
							std::is_same_v<LhsT, tsh::ValueType<>>
					        && std::is_same_v<RhsT, tsh::ValueType<>>
						) {
							using enum code::BuiltinBinary;
							switch (expr.operation) {
							case MetaEq:
								return CompileTimeValue(lhs == rhs);
							case MetaNeq:
								return CompileTimeValue(lhs != rhs);
							default:
								CORE_UNREACHABLE();
							}
						} else {
							return CouldNotShortPath{};
						}
					},
					lhs_ctv.getStorage(),
					rhs_ctv.getStorage()
				);
			}

			void visitUnaryOperatorExpr(const code::UnaryOperatorExpr& expr) final {
				auto expr_result = evalHoutExpr(ctx, expr.expr.ref());
				if (expr_result.hasFailed()) {
					result = query::Failed();
					return;
				}

				const auto& ctv = expr_result.valueOrThrow();


				result = std::visit(
					[&](auto&& val) -> TreeEvalResult {
						using T = std::decay_t<decltype(val)>;
						using enum code::BuiltinUnary;

						if constexpr (std::is_same_v<T, NumericValue>) {
							switch (expr.operation) {
							case IntegerNegation:
							case FloatNegation:
								return std::visit(
									[&](auto&& num_val) -> TreeEvalResult {
										using NumT = std::decay_t<decltype(num_val)>;
										if constexpr (std::is_unsigned_v<NumT>)
											return CouldNotShortPath{};
										else {
											// @note: static cast is needed here. Since cpp
											// automatically promotes small int types to i32 if any
											// operation if performed on them.
											return CompileTimeValue{ NumericValue{
												static_cast<NumT>(-num_val) } };
										}
									},
									val.getStorage()
								);
							case IntegerBitNot:
								return std::visit(
									[&](auto&& num_val) -> TreeEvalResult {
										using NumT = std::decay_t<decltype(num_val)>;
										if constexpr (std::is_integral_v<NumT>) {
											return CompileTimeValue{ NumericValue{
												static_cast<NumT>(~num_val) } };
										} else {
											CORE_UNREACHABLE();
										}
									},
									val.getStorage()
								);
							default:
								return CouldNotShortPath{};
							}
						} else if constexpr (std::is_same_v<T, bool>) {
							switch (expr.operation) {
							case code::BuiltinUnary::BooleanNot:
								return CompileTimeValue{ not val };
							default:
								return CouldNotShortPath{};
							}

						} else if constexpr (std::is_same_v<T, tsh::ValueType<>>) {
							switch (expr.operation) {
							case Ref:
							case RefMut:
								return ctv::CompileTimeValue{ val.toRef(
									expr.operation == RefMut ? tsh::ViewAccess::ReadWrite
									                         : tsh::ViewAccess::ReadOnly
								) };
							case Box:
								return ctv::CompileTimeValue{ val.toBox() };
							case Ptr:
							case PtrMut:
								return ctv::CompileTimeValue{
									tsh::ValueType<>::direct(ctx.query<tsh::QueryPointerType>({
										.pointee = val,
										.access  = expr.operation == PtrMut
										             ? tsh::ViewAccess::ReadWrite
										             : tsh::ViewAccess::ReadOnly,
									}))
								};
							case ManyPtr:
							case ManyPtrMut:
								return ctv::CompileTimeValue{
									tsh::ValueType<>::direct(ctx.query<tsh::QueryManyPointerType>({
										.pointee = val,
										.access  = expr.operation == ManyPtrMut
										             ? tsh::ViewAccess::ReadWrite
										             : tsh::ViewAccess::ReadOnly,
									}))
								};
							case CPtr:
							case CPtrMut:
								return ctv::CompileTimeValue{
									tsh::ValueType<>::direct(ctx.query<tsh::QueryCPointerType>({
										.pointee = val,
										.access  = expr.operation == CPtrMut
										             ? tsh::ViewAccess::ReadWrite
										             : tsh::ViewAccess::ReadOnly,
									}))
								};
							case Slice:
							case SliceMut:
								return ctv::CompileTimeValue{
									tsh::ValueType<>::direct(ctx.query<tsh::QuerySliceType>({
										.pointee = val,
										.access  = expr.operation == SliceMut
										             ? tsh::ViewAccess::ReadWrite
										             : tsh::ViewAccess::ReadOnly,
									}))
								};
							default:
								return CouldNotShortPath{};
							}
						} else {
							return CouldNotShortPath{};
						}
					},
					ctv.getStorage()
				);
			}

			void visitTernaryOperatorExpr(const code::TernaryOperatorExpr& expr) final {
				auto cond_result = evalHoutExpr(ctx, expr.condition.ref());
				if (cond_result.hasFailed()) {
					result = query::Failed();
					return;
				}

				bool        condition_is_true = false;
				const auto& cond_ctv          = cond_result.valueOrThrow();
				match_optional(cond_ctv.get<bool>()) {
					opt_some(value) { condition_is_true = value; }
					opt_none {
						CORE_PANIC(
							"Ternary operator got a non boolean value when evaluating the ternary "
							"operator condition"
						);
					}
				}

				if (condition_is_true) {
					auto sub_result = evalHoutExpr(ctx, expr.if_true.ref());
					if (sub_result.hasFailed()) {
						result = query::Failed();
						return;
					}
					result = sub_result.valueOrThrow();
				} else {
					auto sub_result = evalHoutExpr(ctx, expr.if_false.ref());
					if (sub_result.hasFailed()) {
						result = query::Failed();
						return;
					}
					result = sub_result.valueOrThrow();
				}
			}

			void visitChainComparisonExpr(const code::ChainComparisonExpr& chain_expr) final {
				using namespace std::views;

				auto evaluate_subexpr = [this](const base::Box<code::Expr>& expr) {
					return evalHoutExpr(ctx, expr.ref());
				};

				// Each expression is evaluated lazily, when it becomes useful.
				auto evaluated_comps = chain_expr.comparisons | transform(evaluate_subexpr);

				for (const auto& evaluated_comp: evaluated_comps) {
					if (evaluated_comp.hasFailed()) {
						result = query::Failed();
						return;
					}

					if (not evaluated_comp.valueOrThrow().get<bool>().value()) {
						result = CompileTimeValue{ false };
						return;
					}
				}
				result = CompileTimeValue{ true };
			}

			void visitTupleExpr(const code::TupleExpr& expr) final {
				if (not CompileTimeValue::TypeTuple::isValid(expr.expression_type.getValueType())) {
					result = CouldNotShortPath{};
					return;
				}

				std::vector<CompileTimeValue::TypeTuple::Element> elements;

				for (auto& sub_expr: expr.elements) {
					const auto ctv_element_result = evalHoutExpr(ctx, sub_expr.ref());
					if (ctv_element_result.hasFailed()) {
						result = query::Failed();
						return;
					}
					elements.emplace_back(
						CompileTimeValue::TypeTuple::elementFromCtv(ctv_element_result.valueOrThrow())
					);
				}

				result = CompileTimeValue{ CompileTimeValue::TypeTuple{ std::move(elements) } };
			}

			void visitVariantTypeConstructorExpr(const code::VariantTypeConstructorExpr& expr) final {
				std::vector<tsh::ValueType<>> subtypes;

				for (auto& sub_type: expr.subtypes) {
					CORE_ASSERT(
						sub_type->expression_type.getType().getKind() == tsh::Kind::Meta,
						"It's impossible to create a variant of non-type sub-types in HOUT"
					);

					const auto sub_type_ctv = evalHoutExpr(ctx, sub_type.ref());
					if (sub_type_ctv.hasFailed()) {
						result = query::Failed();
						return;
					}

					subtypes.emplace_back(
						sub_type_ctv.valueOrThrow().get<tsh::ValueType<>>().value()
					);
				}

				// Alternatives which differ only in their reference kind or in the view access of
				// their views are the same alternative (e.g. `i32 | ref i32` and `ptr mut i64 | ptr
				// i64`).
				// @note: This normalization is just for error detection. The actual type is created
				// with respect to the ViewAccess.
				const auto alternative = [&](const tsh::ValueType<>& subtype) {
					return tsh::withReadOnlyViews(ctx, tsh::ValueType<>::direct(subtype.getType()));
				};
				for (usize i = 0; i < subtypes.size(); i++) {
					for (usize j = 0; j < i; j++) {
						if (alternative(subtypes.at(i)) == alternative(subtypes.at(j))) {
							const auto position = expr.origin.getStablePosition();
							CORE_ASSERT(
								position.has_value(),
								"Variant type constructor without a source position"
							);
							ctx.log<DuplicateVariantAlternativeError>(
								position.value(),
								makeBox<InteractiveType>(ctx, subtypes.at(j)),
								makeBox<InteractiveType>(ctx, subtypes.at(i))
							);
							result = query::Failed();
							return;
						}
					}
				}

				result = CompileTimeValue{
					tsh::ValueType<>::direct(ctx.query<tsh::QueryVariantType>({ subtypes }))
				};
			}

			void visitFunctionTypeExpr(const code::FunctionTypeExpr& expr) final {
				std::vector<tsh::ValueType<>> parameter_types;
				for (auto& parameter: expr.parameters) {
					const auto parameter_ctv = evalHoutExpr(ctx, parameter.ref());
					if (parameter_ctv.hasFailed()) {
						result = query::Failed();
						return;
					}
					parameter_types.emplace_back(
						parameter_ctv.valueOrThrow().get<tsh::ValueType<>>().value()
					);
				}

				const auto result_ctv = evalHoutExpr(ctx, expr.result.ref());
				if (result_ctv.hasFailed()) {
					result = query::Failed();
					return;
				}

				result
				    = CompileTimeValue{ tsh::ValueType<>::direct(ctx.query<tsh::QueryFunctionType>({
						.parameter_types = std::move(parameter_types),
						.result_type = result_ctv.valueOrThrow().get<tsh::ValueType<>>().value(),
						.kind        = expr.kind,
					})) };
			}

			void visitOptionalTypeConstructorExpr(
				const code::OptionalTypeConstructorExpr& expr
			) final {
				CORE_ASSERT(
					expr.value_type->expression_type.getType().getKind() == tsh::Kind::Meta,
					"It's impossible to create an optional of a non-type in HOUT"
				);

				const auto value_type_ctv = evalHoutExpr(ctx, expr.value_type.ref());
				if (value_type_ctv.hasFailed()) {
					result = query::Failed();
					return;
				}
				const auto value_type
				    = value_type_ctv.valueOrThrow().get<tsh::ValueType<>>().value();

				if (value_type.getType() == getOptionalNoneType(ctx).getType()) {
					const auto position = expr.origin.getStablePosition();
					CORE_ASSERT(
						position.has_value(), "Optional type constructor without a source position"
					);
					ctx.log<DuplicateVariantAlternativeError>(
						position.value(),
						makeBox<InteractiveType>(ctx, value_type),
						makeBox<InteractiveType>(ctx, getOptionalNoneType(ctx))
					);
					result = query::Failed();
					return;
				}

				result = CompileTimeValue{
					tsh::ValueType<>::direct(ctx.query<tsh::QueryOptionalType>({ value_type }))
				};
			}

			void visitSequenceExpr(const code::SequenceExpr& seq) final {
				auto sub_result = evalHoutExpr(ctx, seq.expressions.back().ref());
				if (sub_result.hasFailed()) {
					result = query::Failed();
					return;
				}
				result = sub_result.valueOrThrow();
			}

			void visitCastExpr(const code::CastExpr& cast) final {
				auto expr_to_cast = evalHoutExpr(ctx, cast.source_expr.ref());
				if (expr_to_cast.hasFailed()) {
					result = query::Failed();
					return;
				}
				const auto& ctv = expr_to_cast.valueOrThrow();
				if (cast.source_expr->expression_type.getType() == cast.target_type.getType()) {
					result = ctv;
					return;
				}

				const auto& target_type   = cast.target_type.getType();
				const bool  to_numeric    = target_type.getKind() == tsh::Kind::Integral
				                         or target_type.getKind() == tsh::Kind::Float;
				const bool  to_char       = target_type.getKind() == tsh::Kind::Char;
				const auto  maybe_numeric = ctv.get<NumericValue>();
				const auto  maybe_char    = ctv.get<char>();
				CORE_ASSERT(
					not((maybe_numeric or maybe_char) and (to_numeric or to_char))
				        or cast.target_type.getRefKind() == tsh::ReferenceKind::Direct,
					"A cast of a number or a char to a number or a char must give a direct value"
				);

				// Only casts between numbers and chars are evaluated here. Any other cast, and a
				// value that does not fit its target, is left to the VM.
				result = CouldNotShortPath{};
				if (maybe_numeric and to_numeric) {
					// numeric -> numeric
					if (auto casted = maybe_numeric->castTo(target_type))
						result = CompileTimeValue{ casted.value() };
				} else if (maybe_numeric and to_char) {
					// numeric -> char: a char is an unsigned byte
					if (auto byte = maybe_numeric->coerceTo<std::uint8_t>())
						result = CompileTimeValue{ static_cast<char>(byte.value()) };
				} else if (maybe_char and to_numeric) {
					// char -> numeric: the char's unsigned byte value, as at runtime
					const NumericValue byte{ static_cast<std::uint8_t>(maybe_char.value()) };
					if (auto casted = byte.castTo(target_type))
						result = CompileTimeValue{ casted.value() };
				}
			}

			void visitMoveExpr(const code::MoveExpr& expr) final {
				// @TODO: #3106 Once move constructors exist. Moves in TreeEval should only be
				// allowed on trivially movable types, other should CouldNotShortPath.
				auto sub_result = evalHoutExpr(ctx, expr.inner.ref());
				if (sub_result.hasFailed()) {
					result = query::Failed();
					return;
				}
				result = sub_result.valueOrThrow();
			}

			void visitDefaultValueExpr(const code::DefaultValueExpr& expr) final {
				// A zeroed `ref`/`box` is a null reference, which has no compile-time value.
				if (expr.type.getRefKind() != tsh::ReferenceKind::Direct) {
					result = CouldNotShortPath{};
					return;
				}
				const tsh::AbstractType type = expr.type.getType();
				switch (type.getKind()) {
				case tsh::Kind::Integral:
				case tsh::Kind::Float: {
					// Creates a 0 initialized numeric by default.
					auto numeric_result = ctv::NumericValue::createOfType(type);
					result              = ctv::CompileTimeValue(numeric_result.expect(
						base::strConcat("Failed to create 0 of type: ", type.toString())
					));
					break;
				}
				case tsh::Kind::Bool: {
					result = ctv::CompileTimeValue(false);
					break;
				}
				case tsh::Kind::Char: {
					result = ctv::CompileTimeValue('\0');
					break;
				}
				default:
					result = CouldNotShortPath{};
				}
			}

			/**
			 * @brief Recursively lifts a CompileTimeValue representing a type, a tuple of types,
			 * or a unit to a type.
			 * @note Assumes that the CTV can be lifted to a type, because it assumes that
			 * this has been checked beforehand (e.g. by coercions). Panics if this is not the case.
			 */
			static tsh::ValueType<> liftCTVToTypeRecursively(
				query::Context& ctx, const CompileTimeValue& ctv
			) {
				variant_match(ctv.getStorage()) {
					variant_case(tsh::ValueType<>, value_type) { return value_type; }
					variant_case_novalue(CompileTimeValue::UnitCTV) {
						return tsh::ValueType<>::direct(tsh::getUnitType());
					}
					variant_case(CompileTimeValue::TypeTuple, tuple) {
						std::vector<tsh::ValueType<>> element_types;
						element_types.reserve(tuple.getElements().size());
						for (const auto& element: tuple.getElements())
							element_types.emplace_back(liftCTVToTypeRecursively(
								ctx, CompileTimeValue::TypeTuple::elementToCtv(element)
							));
						return tsh::ValueType<>::direct(
							ctx.query<tsh::QueryTupleType>({ std::move(element_types) })
						);
					}
				}
				CORE_UNREACHABLE();
			}

			void visitLiftToTypeExpr(const code::LiftToTypeExpr& lift) final {
				auto ctv_to_lift = evalHoutExpr(ctx, lift.value_expr.ref());
				if (ctv_to_lift.hasFailed()) {
					result = query::Failed();
					return;
				}
				// Panics if the CTV cannot be lifted to a type.
				// This is fine, because we assume that this has been checked beforehand by HOUT.
				result
				    = CompileTimeValue(liftCTVToTypeRecursively(ctx, ctv_to_lift.valueOrThrow()));
			}

			void visitReusableExpr(const code::ReusableExpr& reusable) final {
				// We use the query to cache the inner expression between reusable expressions.
				auto inner_result
				    = ctx.query<QueryEvaluateHOUTExpression>({ reusable.inner.ref() });
				if (inner_result.hasFailed()) {
					result = query::Failed();
					return;
				}
				result = inner_result.valueOrThrow();
			}

			void visitVariantConstructExpr(const code::VariantConstructExpr&) final {
				result = CouldNotShortPath{};
			}

			void visitMatchExpr(const code::MatchExpr&) final { result = CouldNotShortPath{}; }

			void visitAccessExpr(const code::AccessExpr&) final { result = CouldNotShortPath{}; }

			void visitRefOfExpr(const code::RefOfExpr&) final { result = CouldNotShortPath{}; }

			void visitPtrOfExpr(const code::PtrOfExpr&) final { result = CouldNotShortPath{}; }

			void visitDerefExpr(const code::DerefExpr&) final { result = CouldNotShortPath{}; }

			void visitCreateAggregateExpr(const code::CreateAggregateExpr&) final {
				result = CouldNotShortPath{};
			}

			void visitBlockExpr(const code::BlockExpr&) final { result = CouldNotShortPath{}; }
		};

		/**
		 * @brief A POD to encapsulate the results of `prepareLIRForDVM`.
		 * - `func_to_call` - a mangled name of the function we evaluate.
		 * - `functions` 	- a vector of all LIR functions to compile and load to DVM in order to
		 * 					  evaluate `func_to_call`
		 */
		struct LIRBuildResult final {
			/// Mangled name of the function we evaluate.
			std::string func_to_call;
			/// List of LIR functions and other entites needed to evaluate `func_to_call`.
			lir::LIRUnit lir_unit;
		};

		/**
		 * @brief Collects all data needed to evaluate a function with the given `function_sym_id`
		 * (target function). This includes:
		 *- Collection all function dependencies - collecting all functions which are being called
		 * by the target function.
		 * - Retrieving the mangled name of the target function
		 * - Compiling all of the necessary functions to LIR
		 *
		 * This data along with the argument CTVs is passed to `CompTimeDVM`, compiled to bytecode
		 * and the function with the mangled name is called.
		 *
		 * @return A `QResult` with either a `LIRBuildResult` a (mangled_function_name,
		 * all_necessary_lir_functions) or a `query::Failed` if any of the steps on the way failed.
		 */
		static query::QResult<LIRBuildResult> prepareLIRForDVM(
			query::Context& ctx, SymID function_sym_id
		) {
			// Collect all function dependencies for this function. All functions needed in
			// order to evaluate this one.
			auto& all_dependencies
			    = ctx.query<QueryTransitiveUsedSymbols>(function_sym_id)->valueOrThrow();

			auto mangled_name_function_to_call
			    = ctx.query<mangler::QueryMangledSymbol>({ .symbol_key = function_sym_id });

			// Temporary hout unit used to lower functions to LIR. `all_dependencies` excludes the
			// target function itself, so we lower it explicitly alongside its transitive callees.
			HOUTUnit hout_unit;
			if (implementsQueryCodeOfFun(function_sym_id))
				hout_unit.functions.emplace_back(
					&ctx.query<QueryCodeOfFun>(function_sym_id)->valueOrThrow()
				);
			for (const SymID& func_id: all_dependencies.used_functions) {
				if (not implementsQueryCodeOfFun(func_id)) continue;
				auto& hout_func = ctx.query<QueryCodeOfFun>(func_id)->valueOrThrow();
				hout_unit.functions.emplace_back(&hout_func);
				CORE_DEV_LOG(
					Compiler,
					"Lowered function `",
					hout_func.declaration->original_name,
					"` for comp-time."
				);
			}
			for (const SymID& glob_id: all_dependencies.used_globals) {
				auto& hout_glob = ctx.query<QueryHOUTGlobalData>(glob_id)->valueOrThrow();
				hout_unit.glob_data.emplace_back(&hout_glob);
				CORE_DEV_LOG(
					Compiler, "Lowered global `", hout_glob.original_name, "` for comp-time."
				);
			}
			auto lir_unit
			    = lir::lowerToLIRUnit(ctx, mir::lowerToMIRUnit(ctx, &hout_unit).valueOrThrow());

			// Note: the assumptions bellow might change,
			// for example when we will add consts to comp time.
			// Bare declarations (no lowerable body) are filtered out above, so we compare against
			// the functions actually lowered, not every collected dependency.
			CORE_ASSERT(
				lir_unit.lir_functions.size() == hout_unit.functions.size(),
				"Number of lir functions should be the same as number of lowered dependencies."
			);

			return LIRBuildResult{
				.func_to_call = mangled_name_function_to_call.str(),
				.lir_unit     = std::move(lir_unit),
			};
		}

		/**
		 * @brief Evaluates all argument expressions to CompileTimeValues.
		 */
		static query::QResult<std::vector<CompileTimeValue>> evaluateArguments(
			query::Context& ctx, const std::vector<Box<code::Expr>>& args
		) {
			std::vector<CompileTimeValue> ctv_arguments;
			ctv_arguments.reserve(args.size());

			for (const auto& arg_expr: args) {
				UNPACK_QRESULT(auto arg =, evalHoutExpr(ctx, arg_expr.ref()));
				ctv_arguments.push_back(std::move(arg));
			}

			return ctv_arguments;
		}

		/**
		 * @brief Evaluates a HOUT call expression using DVM Eval.
		 * @return The calculated result represented by CompileTimeValue or a Failed error.
		 */
		static CompTimeEvalResult evaluateFunctionWithVm(
			query::Context& ctx, CRef<code::CallExpr> call_expr
		) {
			const auto callee_sym = getIdentifierExprFunctionID(call_expr->callee.ref());
			if (!callee_sym.has_value()) return evaluateExprWithVm(ctx, call_expr);

			const SymID function_sym_id = callee_sym.value();

			auto args_result = evaluateArguments(ctx, call_expr->arguments);
			if (args_result.hasFailed()) return query::Failed();
			auto ctv_arguments = std::move(args_result.valueOrThrow());

			auto lir_build_result = prepareLIRForDVM(ctx, function_sym_id);
			if (lir_build_result.hasFailed()) return query::Failed();
			const auto& [func_to_call_name, lir_unit] = lir_build_result.valueOrThrow();

			// Retrieve the functions return type.
			auto callee_abs_type = call_expr->callee->expression_type.getValueType().getType();
			CORE_ASSERT(
				callee_abs_type.getKind() == tsh::Kind::Function,
				"Attempting to call a non_function type during VM compile time evaluation"
			);
			tsh::FunctionAbstractType func_type(callee_abs_type);

			const auto& parameter_types = func_type.getParameterTypes();
			CORE_ASSERT(
				parameter_types.size() == ctv_arguments.size(),
				"Argument count does not match the parameter count of the called function."
			);
			std::vector<CompileTimeValue> lir_arguments;
			for (const auto& [argument, parameter_type]:
			     std::views::zip(ctv_arguments, parameter_types))
				if (parameter_type.getType().carriesInformation(ctx))
					lir_arguments.push_back(argument);

			auto vm_eval_result = executeInVm(
				ctx, func_to_call_name, lir_unit, lir_arguments, func_type.getResultType()
			);

			if (!vm_eval_result) {
				ctx.log<dia::PlaceholderError>(
					"Compile time evaluation of this function call failed or "
					"returned unsupported result.",
					call_expr->origin.getStablePosition(),
					base::strConcat("Detailed reason: ", vm_eval_result.error().message)
				);
				return query::Failed();
			}
			return vm_eval_result.value();
		}

		/**
		 * @brief Logs an error for every variable or parameter used inside the `expr` tree, except
		 * the ones declared inside it (match bindings and block-local variables).
		 * @return Bad if any such usage was found, Ok otherwise.
		 */
		static base::OkBad reportVariablesInConstExpr(query::Context& ctx, const code::Expr& expr) {
			base::OkBad               result = base::OK;
			std::unordered_set<SymID> declared_inside;
			code::walkExprTree(expr, [&](const auto& node) {
				using Node = std::remove_cvref_t<decltype(node)>;
				if constexpr (std::same_as<Node, code::MatchExpr>) {
					for (const auto& match_case: node.cases)
						if_opt_some(match_case.binding, binding) declared_inside.insert(binding);
				} else if constexpr (std::same_as<Node, code::VariableStmt>) {
					declared_inside.insert(node.helios_symbol);
				} else if constexpr (std::same_as<Node, code::IdentifierExpr>) {
					const auto symbol_kind = kind(node.symbol);
					if (symbol_kind != SymbolKind::Variable and symbol_kind != SymbolKind::Parameter)
						return;
					if (declared_inside.contains(node.symbol)) return;
					ctx.log<dia::PlaceholderError>(
						"Expression cannot be evaluated at compile-time.",
						node.origin.getStablePosition(),
						base::strConcat(
							"Using the variable `",
							name(node.symbol),
							"` in a constant expression is invalid."
						)
					);
					result = base::BAD;
				}
			});
			return result;
		}

		/**
		 * @brief Evaluates any HOUT expression using DVM Eval, by wrapping it into a generated
		 * function returning it.
		 * @return The calculated result represented by CompileTimeValue or a Failed error.
		 */
		static CompTimeEvalResult evaluateExprWithVm(query::Context& ctx, CRef<code::Expr> expr) {
			if (reportVariablesInConstExpr(ctx, *expr).isBad()) return query::Failed();

			const SymID function_sym_id = repl::queryCompTimeExpressionWrapperSymbol(
				ctx, base::StrID("__comp_time_expr_wrapper"), expr->clone()
			);
			UNPACK_QRESULT(auto lir_build =, prepareLIRForDVM(ctx, function_sym_id));
			const auto& [func_to_call_name, lir_unit] = std::move(lir_build);
			auto return_type                          = expr->expression_type.getValueType();
			auto vm_eval_result = executeInVm(ctx, func_to_call_name, lir_unit, {}, return_type);

			if (!vm_eval_result) {
				ctx.log<dia::PlaceholderError>(
					"Compile time evaluation of this expression failed.",
					expr->origin.getStablePosition(),
					base::strConcat("Detailed reason: ", vm_eval_result.error().message)
				);
				return query::Failed();
			}
			return vm_eval_result.value();
		}

		/**
		 * @brief Evaluates a HOUT expression using TreeEval.
		 * @return The calculated result represented by CompileTimeValue, a CouldNotShortPath
		 * error if the expression was too complicated for tree eval or a Failed error.
		 */
		static auto evaluateWithTreeEval(query::Context& ctx, CRef<code::Expr> expr)
			-> TreeEvalResult {
			TreeEvalVisitor visitor(ctx);
			expr->acceptVisitor(visitor);
			return visitor.result;
		}

		/**
		 * @brief Evaluates a HOUT expression using TreeEval or VMEval if the expression is to
		 * complex for tree eval.
		 * @return The calculated result represented by CompileTimeValue or a Failed error.
		 */
		static auto evalHoutExpr(query::Context& ctx, CRef<code::Expr> expr) -> PResult {
			// Try evaluating with TreeEval(Short Path).
			UNPACK_QRESULT(TreeEvalValue tree_eval =, evaluateWithTreeEval(ctx, expr));

			variant_match(tree_eval) {
				variant_case(CompileTimeValue, ctv) { return ctv; }
				variant_case(CouldNotShortPath, _) {
					if (const auto* call_expr = dynamic_cast<const code::CallExpr*>(expr.get()))
						return evaluateFunctionWithVm(ctx, call_expr);
					return evaluateExprWithVm(ctx, expr);
				}
				variant_default { CORE_PANIC("Unexpected TreeEvalResult variant."); }
			}
			CORE_UNREACHABLE();
		}

		static auto provide(query::Context& ctx, const QKey key) -> PResult {
			return evalHoutExpr(ctx, key.expr);
		}

		QUERY_AUTO_CACHE_COPY
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryEvaluateHOUTExpression);

	CompTimeEvalResult getTypeCTVFromPST(
		query::Context& ctx, pst::GenericPSTQueryKey<pst::ExprElement> pst_expr
	) {
		const auto hout_qresult = getHoutOfExprWithExpectedType(
			ctx, pst_expr, tsh::ValueType<>::direct(tsh::getMetaType())
		);

		UNPACK_QRESULT_MOVE(const auto& hout =, hout_qresult);
		UNPACK_QRESULT(auto ctv =, ctx.query<QueryEvaluateHOUTExpression>({ hout.ref() }));
		return ctv;
	}

	query::QResult<bool> getBoolCTVFromPST(
		query::Context& ctx, pst::GenericPSTQueryKey<pst::ExprElement> pst_expr
	) {
		const auto hout_qresult = getHoutOfExprWithExpectedType(
			ctx, pst_expr, tsh::ValueType<>::direct(tsh::getBoolType())
		);
		UNPACK_QRESULT_MOVE(const auto& hout =, hout_qresult);
		UNPACK_QRESULT(auto ctv =, ctx.query<QueryEvaluateHOUTExpression>({ hout.ref() }));

		return ctv.get<bool>().value();
	}
}
