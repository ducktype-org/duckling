// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "coercions.hpp"

#include <ctv/numeric_value.hpp>
#include <helios/attributes/builtins.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/symbols/lang_primitives.hpp>
#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/tsh/coercions/coercion_node.hpp>
#include <helios/tsh/coercions/passing.hpp>
#include <helios/tsh/coercions/queries.hpp>
#include <helios/tsh/coercions/value_source.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/query_errors.hpp>

#include <cmath>
#include <limits>
#include <ranges>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace compiler::helios::coercions {
	namespace {
		using namespace code;
		using tsh::coercions::CoercionNode;
		using tsh::coercions::CoercionStep;
		using tsh::coercions::ValueSource;

		namespace step = tsh::coercions::coercion_step;

		[[noreturn]] void failNotImplemented(
			query::Context& ctx, std::string what, const Expr& position
		) {
			ctx.log<dia::NotYetImplementedCodeError>(std::move(what), position.getPosition());
			query::throwFailed();
		}

		/**
		 * @brief Creates a `ValueSource` of @p expr. Contains the `ExpressionType`s of the value
		 * and its sub-`ExpressionType`s if the value needs it (i.e. is a tuple literal, everything
		 * else is a single value).
		 */
		ValueSource valueSourceOf(const CRef<Expr> expr) {
			const auto* literal = dynamic_cast<const TupleExpr*>(expr.get());
			if (literal == nullptr || expr->expression_type.getType().getKind() != tsh::Kind::Tuple)
				return ValueSource::singleValueSource(expr->expression_type);

			std::vector<ValueSource> elements;
			elements.reserve(literal->elements.size());
			for (const auto& element: literal->elements)
				elements.push_back(valueSourceOf(element.ref()));

			return ValueSource::nestedValueSource(expr->expression_type, std::move(elements));
		}

		/**
		 * @brief The exact value of @p left @p operation @p right, or nothing when it overflows
		 * `i64` or is not defined (division by zero, a shift by a negative or too big amount).
		 */
		base::Optional<i64> evaluateIntegerOperation(BuiltinBinary operation, i64 left, i64 right) {
			using enum BuiltinBinary;
			i64 result = 0;
			switch (operation) {
			case IntegerAdd:
				if (__builtin_add_overflow(left, right, &result)) return {};
				return result;
			case IntegerSub:
				if (__builtin_sub_overflow(left, right, &result)) return {};
				return result;
			case IntegerMul:
				if (__builtin_mul_overflow(left, right, &result)) return {};
				return result;
			case IntegerDiv:
			case IntegerMod:
				if (right == 0 || (left == std::numeric_limits<i64>::min() && right == -1))
					return {};
				return operation == IntegerDiv ? left / right : left % right;
			case IntegerBitAnd:
				return left & right;
			case IntegerBitOr:
				return left | right;
			case IntegerBitXor:
				return left ^ right;
			case IntegerShl:
				if (right < 0 || right >= 63) return {};
				if (__builtin_mul_overflow(left, i64{ 1 } << right, &result)) return {};
				return result;
			case IntegerShr:
				if (right < 0 || right >= 64) return {};
				return left >> right;
			default:
				return {};
			}
		}

		/**
		 * @brief The value of @p left @p operation @p right, or nothing when @p operation is not
		 * an arithmetic operation on floating-point numbers.
		 */
		base::Optional<f64> evaluateFloatOperation(BuiltinBinary operation, f64 left, f64 right) {
			using enum BuiltinBinary;
			switch (operation) {
			case FloatAdd:
				return left + right;
			case FloatSub:
				return left - right;
			case FloatMul:
				return left * right;
			case FloatDiv:
				return left / right;
			case FloatMod:
				return std::fmod(left, right);
			default:
				return {};
			}
		}

		/**
		 * @brief Whether @p expr is a direct `i64` or `f64`, the type of an unsuffixed literal.
		 */
		bool hasDefaultLiteralType(const Expr& expr) {
			const tsh::ValueType<> type = expr.expression_type.getValueType();
			if (type.getRefKind() != tsh::ReferenceKind::Direct) return false;
			if (type.getType().getKind() == tsh::Kind::Float)
				return usize(tsh::FloatAbstractType{ type.getType() }.getSize()) == 64;
			if (type.getType().getKind() != tsh::Kind::Integral) return false;

			const tsh::IntegralAbstractType integral{ type.getType() };
			return usize(integral.getSize()) == 64
			    && integral.getSignedness() == tsh::IntegralAbstractType::Signedness::Signed;
		}

		/**
		 * @brief The exact value of a numeric literal expression (see `isNumericLiteralExpr`): an
		 * `i64` for integers, an `f64` for floating-point numbers. Nothing when @p expr is not
		 * such an expression, or when an integer does not fit into `i64` at some point of the
		 * evaluation.
		 */
		base::Optional<numeric_value::NumericValue> literalExprValue(const Expr& expr) {
			using numeric_value::NumericValue;

			if (const auto* literal = dynamic_cast<const LiteralNumericExpr*>(&expr)) {
				if (not literal->value.isIntegral()) {
					auto value = literal->value.coerceTo<f64>();
					if (not value.has_value()) return {};
					return NumericValue(value.value());
				}
				auto value = literal->value.coerceTo<i64>();
				if (not value.has_value()) return {};
				return NumericValue(value.value());
			}

			// The operations are evaluated in `i64` / `f64`, so they give the value the program
			// computes only when this is the type of the expression.
			if (not hasDefaultLiteralType(expr)) return {};

			if (const auto* unary = dynamic_cast<const UnaryOperatorExpr*>(&expr)) {
				auto value = literalExprValue(*unary->expr);
				if (not value.has_value()) return {};
				const auto integer  = value->template get<i64>();
				const auto floating = value->template get<f64>();

				switch (unary->operation) {
				case BuiltinUnary::IntegerNegation:
					if (not integer.has_value()
					    || integer.value() == std::numeric_limits<i64>::min())
						return {};
					return NumericValue(-integer.value());
				case BuiltinUnary::IntegerBitNot:
					if (not integer.has_value()) return {};
					return NumericValue(~integer.value());
				case BuiltinUnary::FloatNegation:
					if (not floating.has_value()) return {};
					return NumericValue(-floating.value());
				default:
					return {};
				}
			}

			if (const auto* binary = dynamic_cast<const BinaryOperatorExpr*>(&expr)) {
				auto left  = literalExprValue(*binary->lhs);
				auto right = literalExprValue(*binary->rhs);
				if (not left.has_value() || not right.has_value()) return {};

				if (left->isIntegral() && right->isIntegral()) {
					auto result = evaluateIntegerOperation(
						binary->operation,
						left->template get<i64>().value(),
						right->template get<i64>().value()
					);
					if (not result.has_value()) return {};
					return NumericValue(result.value());
				}
				if (left->isIntegral() || right->isIntegral()) return {};

				auto result = evaluateFloatOperation(
					binary->operation,
					left->template get<f64>().value(),
					right->template get<f64>().value()
				);
				if (not result.has_value()) return {};
				return NumericValue(result.value());
			}

			return {};
		}

		/**
		 * @brief The value of the numeric literal expression @p from (see `isNumericLiteralExpr`)
		 * converted into @p target, if @p target is another numeric type of the same kind and the
		 * value fits into it. An integer only converts into an integer type, a floating-point
		 * number only into a floating-point type.
		 */
		base::Optional<numeric_value::NumericValue> narrowedLiteralValue(
			const CRef<Expr> from, const tsh::ValueType<>& target
		) {
			if (target.getRefKind() != tsh::ReferenceKind::Direct) return {};

			const tsh::ValueType<> source = from->expression_type.getValueType();
			if (source.getRefKind() != tsh::ReferenceKind::Direct) return {};

			const tsh::Kind kind = source.getType().getKind();
			if (kind != tsh::Kind::Integral && kind != tsh::Kind::Float) return {};
			if (target.getType().getKind() != kind || source.getType() == target.getType())
				return {};

			const auto value = literalExprValue(*from);
			if (not value.has_value()) return {};

			// A floating-point number is rounded to the nearest value of the narrower type, like
			// `var x: f32 = 0.1;`. It only has to be in its range.
			const auto as_f64 = value->template get<f64>();
			if (as_f64.has_value()
			    && usize(tsh::FloatAbstractType{ target.getType() }.getSize()) == 32) {
				if (std::isfinite(as_f64.value())
				    && std::abs(as_f64.value()) > std::numeric_limits<f32>::max())
					return {};
				return numeric_value::NumericValue(static_cast<f32>(as_f64.value()));
			}

			return value->castTo(target.getType());
		}

		/**
		 * @brief The value put into the box by @p from, when @p from is `new <value>`, i.e. a
		 * `boxAlloc` call cast to a `box` (see `makeBoxAllocCall`) of a numeric literal expression.
		 */
		const Expr* newOfLiteralExpr(query::Context& ctx, const Expr& from) {
			const auto* cast = dynamic_cast<const CastExpr*>(&from);
			if (cast == nullptr || cast->target_type.getRefKind() != tsh::ReferenceKind::Box)
				return nullptr;

			const auto* call = dynamic_cast<const CallExpr*>(cast->source_expr.get());
			if (call == nullptr || call->arguments.size() != 1) return nullptr;

			const auto* callee = dynamic_cast<const IdentifierExpr*>(call->callee.get());
			const Expr& value  = *call->arguments.front();
			if (callee == nullptr || not isNumericLiteralExpr(value)) return nullptr;

			const SymID alloc = bakeLanguagePrimitiveWithTypes(
				ctx, LanguagePrimitive::BoxAlloc, { value.expression_type.getValueType().toDirect() }
			);
			return callee->symbol == alloc ? &value : nullptr;
		}

		/**
		 * @brief The coercion of a literal @p from which the type rules refused, but which its
		 * value allows: a numeric literal into a numeric @p target type its value fits into (see
		 * `narrowedLiteralValue`, ranked as a `Numeric` conversion) or into the only variant
		 * alternative it fits into, or a tuple/array literal whose elements each coerce into the
		 * matching component of @p target, like `(1, 2)` into `(i32, i32)`.
		 */
		base::Optional<Coercion> literalNarrowing(
			query::Context& ctx, const CRef<Expr> from, const tsh::ValueType<>& target
		) {
			CoercionNode node{
				.source = from->expression_type.getValueType(),
				.target = target,
				.steps  = {},
				.rank   = tsh::coercions::CoercionRank::identity(),
			};

			if (narrowedLiteralValue(from, target).has_value()) {
				node.append({ .kind = step::Numeric{}, .result = target });
				return Coercion::successfulCoercion(from->expression_type, std::move(node));
			}

			// `new <literal>` is boxed as the narrower type, like `var b: box i32 = new 42;`.
			if (target.getRefKind() == tsh::ReferenceKind::Box) {
				const Expr* value = newOfLiteralExpr(ctx, *from);
				if (value == nullptr
				    || not narrowedLiteralValue(CRef<Expr>(value), target.toDirect()).has_value())
					return {};

				node.append({ .kind = step::Numeric{}, .result = target });
				return Coercion::successfulCoercion(from->expression_type, std::move(node));
			}

			// A numeric literal is packed into the only variant alternative its value fits into.
			if (target.getRefKind() == tsh::ReferenceKind::Direct
			    && target.getType().getKind() == tsh::Kind::Variant) {
				const auto& alternatives
					= target.getType().as<tsh::VariantAbstractType>().getUnderlyingTypes();
				base::Optional<usize> fitting;
				for (usize index = 0; index < alternatives.size(); ++index) {
					if (not narrowedLiteralValue(from, alternatives[index]).has_value()) continue;
					if (fitting.has_value()) return {};
					fitting = index;
				}
				if (not fitting.has_value()) return {};

				node.append({ .kind = step::Numeric{}, .result = alternatives[fitting.value()] });
				node.append({ .kind   = step::VariantPack{ .alternative = fitting.value() },
				              .result = target });
				return Coercion::successfulCoercion(from->expression_type, std::move(node));
			}

			// An array literal whose elements each coerce into the element type of @p target.
			const auto* array = dynamic_cast<const CreateAggregateExpr*>(from.get());
			if (array != nullptr && not array->per_element_body.has_value()
			    && target.getRefKind() == tsh::ReferenceKind::Direct
			    && target.getType().getKind() == tsh::Kind::StaticArray
			    && from->expression_type.getType().getKind() == tsh::Kind::StaticArray) {
				const auto target_array = target.getType().as<tsh::StaticArrayAbstractType>();
				if (target_array.getSize() != array->values.size() || array->values.empty())
					return {};

				std::vector<CoercionNode> parts;
				parts.reserve(array->values.size());
				for (const auto& element: array->values) {
					Coercion part = coercionOf(ctx, element.ref(), target_array.getElementType());
					if (not part.isValid()) return {};
					parts.push_back(part.getRoot());
				}

				node.append({ .kind   = step::Elementwise{ .parts = std::move(parts) },
				              .result = target });
				return Coercion::successfulCoercion(from->expression_type, std::move(node));
			}

			const auto* tuple = dynamic_cast<const TupleExpr*>(from.get());
			if (tuple == nullptr || target.getRefKind() != tsh::ReferenceKind::Direct
			    || target.getType().getKind() != tsh::Kind::Tuple
			    || from->expression_type.getType().getKind() != tsh::Kind::Tuple)
				return {};

			const auto& components = target.getType().as<tsh::TupleAbstractType>().getComponents();
			if (components.size() != tuple->elements.size()) return {};

			std::vector<CoercionNode> parts;
			parts.reserve(components.size());
			for (auto&& [element, component]: std::views::zip(tuple->elements, components)) {
				Coercion part = coercionOf(ctx, element.ref(), component);
				if (not part.isValid()) return {};
				parts.push_back(part.getRoot());
			}

			node.append({ .kind = step::Elementwise{ .parts = std::move(parts) }, .result = target }
			);
			return Coercion::successfulCoercion(from->expression_type, std::move(node));
		}

		Box<Expr> applyNode(query::Context& ctx, const CoercionNode& node, Box<Expr> from);

		/**
		 * @brief Whether performing @p part on a component read out of an existing tuple would
		 * take something the tuple owns, which is a partial move which is not yet supported.
		 */
		bool takesOwnedComponent(query::Context& ctx, const CoercionNode& part) {
			// Reading the pointee out of a `ref`/`box` never takes the reference itself.
			if (part.derefs()) return false;

			// @TODO: #1711 A function type does not know whether it is trivially copyable yet.
			if (part.source.getType().getKind() == tsh::Kind::Function) return false;

			return not tsh::coercions::isCopiedByBytes(ctx, part.source);
		}

		/**
		 * @brief Rebuilds a tuple out of its components, each coerced on its own by @p parts.
		 */
		Box<Expr> applyElementwise(
			query::Context& ctx, const std::vector<CoercionNode>& parts, Box<Expr> whole
		) {
			const auto origin = whole->origin.generatedFrom();

			// Case 1: We have a tuple literal. We go over the components, coerce them and create a
			// new tuple.
			if (auto* literal = dynamic_cast<TupleExpr*>(whole.get())) {
				CORE_ASSERT(
					literal->elements.size() == parts.size(),
					"A tuple literal is coerced by exactly one part per element."
				);

				std::vector<Box<Expr>> elements;
				elements.reserve(parts.size());
				for (auto&& [part, element]: std::views::zip(parts, literal->elements))
					elements.push_back(applyNode(ctx, part, std::move(element)));

				return makeBox<TupleExpr>(ctx, origin, std::move(elements));
			}

			// Case 2: We have a tuple value. We have to extract all of its components and create a
			// new tuple. The first read of a component evaluates the tuple, every read after it
			// reuses the stored value.
			for (const CoercionNode& part: parts)
				if (takesOwnedComponent(ctx, part))
					failNotImplemented(
						ctx,
						base::strConcat(
							"Taking a component of type `",
							part.source.sourceTypeName(ctx),
							"` out of an existing tuple is not supported yet."
						),
						*whole
					);

			const auto source_tuple = whole->expression_type.getType().as<tsh::TupleAbstractType>();
			const std::vector<SymID>& fields
				= ctx.query<QueryTupleTypeData>(source_tuple)->valueOrThrow().members;

			Box<ReusableExpr>      tuple = makeBox<ReusableExpr>(ctx, std::move(whole));
			std::vector<Box<Expr>> reads
				= std::views::iota(usize{ 1 }, parts.size())
			    | std::views::transform([&](usize) -> Box<Expr> { return tuple->nextUse(); })
			    | std::ranges::to<std::vector>();
			reads.insert(reads.begin(), std::move(tuple));

			std::vector<Box<Expr>> components;
			components.reserve(parts.size());

			for (auto&& [part, read, field]: std::views::zip(parts, reads, fields)) {
				auto component = makeBox<AccessExpr>(ctx, origin, std::move(read), field);
				components.push_back(applyNode(ctx, part, std::move(component)));
			}

			return makeBox<TupleExpr>(ctx, origin, std::move(components));
		}

		Box<Expr> applyStep(
			query::Context& ctx, const step::RefOf&, const tsh::ValueType<>&, Box<Expr> from
		) {
			const auto origin = from->origin.generatedFrom();
			return makeBox<RefOfExpr>(ctx, origin, std::move(from));
		}

		Box<Expr> applyStep(
			query::Context& ctx, const step::Deref&, const tsh::ValueType<>&, Box<Expr> from
		) {
			const auto origin = from->origin.generatedFrom();
			return makeBox<DerefExpr>(ctx, origin, std::move(from));
		}

		Box<Expr> applyStep(query::Context&, const step::HandOver&, const tsh::ValueType<>&, Box<Expr>) {
			CORE_PANIC("HandOver node should never appear in an `ExpressionType` coercion");
		}

		Box<Expr> applyStep(
			query::Context& ctx, const step::ImplicitMove&, const tsh::ValueType<>&, Box<Expr> from
		) {
			const auto origin = from->origin.generatedFrom();
			return makeBox<MoveExpr>(ctx, origin, std::move(from), MoveExpr::MoveKind::Implicit);
		}

		Box<Expr> applyStep(
			query::Context&,
			const step::ViewAccessRelax&,
			const tsh::ValueType<>& result,
			Box<Expr>               from
		) {
			// Only what may be done with the value changes, the value itself does not.
			from->expression_type
				= tsh::ExpressionType<>(result, from->expression_type.getValueCategory());
			return from;
		}

		Box<Expr> applyStep(
			query::Context& ctx, const step::Numeric&, const tsh::ValueType<>& result, Box<Expr> from
		) {
			// A numeric literal expression is converted at compile time, so it becomes a literal.
			if (auto narrowed = narrowedLiteralValue(from.ref(), result))
				return makeBox<LiteralNumericExpr>(ctx, from->origin, narrowed.value());

			// `new <literal>` into a narrower box, see `literalNarrowing`.
			if (result.getRefKind() == tsh::ReferenceKind::Box) {
				const Expr* value = newOfLiteralExpr(ctx, *from);
				CORE_ASSERT(value != nullptr, "Only `new <literal>` is converted into a box.");
				auto narrowed = narrowedLiteralValue(CRef<Expr>(value), result.toDirect());
				CORE_ASSERT(narrowed.has_value(), "The boxed literal fits into the narrower type.");
				return makeBoxAllocCall(
					ctx,
					from->origin,
					makeBox<LiteralNumericExpr>(ctx, value->origin, narrowed.value())
				);
			}

			const auto origin = from->origin.generatedFrom();
			return makeBox<CastExpr>(ctx, origin, std::move(from), result);
		}

		Box<Expr> applyStep(
			query::Context& ctx, const step::ZeroCheck&, const tsh::ValueType<>&, Box<Expr> from
		) {
			return buildZeroCheck(ctx, std::move(from));
		}

		Box<Expr> applyStep(
			query::Context& ctx, const step::LiftToType&, const tsh::ValueType<>&, Box<Expr> from
		) {
			const auto origin = from->origin.generatedFrom();
			return makeBox<LiftToTypeExpr>(ctx, origin, std::move(from));
		}

		Box<Expr> applyStep(
			query::Context& ctx,
			const step::RetypeVoid&,
			const tsh::ValueType<>& result,
			Box<Expr>               from
		) {
			const auto origin = from->origin.generatedFrom();
			return makeBox<CastExpr>(ctx, origin, std::move(from), result);
		}

		Box<Expr> applyStep(
			query::Context&          ctx,
			const step::Elementwise& elementwise,
			const tsh::ValueType<>&  result,
			Box<Expr>                from
		) {
			// An array literal is rebuilt out of its coerced elements.
			if (auto* literal = dynamic_cast<CreateAggregateExpr*>(from.get());
			    literal != nullptr && result.getType().getKind() == tsh::Kind::StaticArray) {
				CORE_ASSERT(
					literal->values.size() == elementwise.parts.size()
						&& not literal->per_element_body.has_value(),
					"An array literal is coerced by exactly one part per element."
				);

				std::vector<Box<Expr>> elements;
				elements.reserve(elementwise.parts.size());
				for (auto&& [part, element]: std::views::zip(elementwise.parts, literal->values))
					elements.push_back(applyNode(ctx, part, std::move(element)));

				return makeBox<CreateAggregateExpr>(
					ctx, from->origin.generatedFrom(), result.getType(), std::move(elements)
				);
			}

			return applyElementwise(ctx, elementwise.parts, std::move(from));
		}

		Box<Expr> applyStep(
			query::Context&          ctx,
			const step::VariantPack& packing,
			const tsh::ValueType<>&  result,
			Box<Expr>                from
		) {
			const auto origin = from->origin.generatedFrom();
			return makeBox<VariantConstructExpr>(
				ctx, origin, std::move(from), result, packing.alternative
			);
		}

		Box<Expr> applyStep(
			query::Context& ctx, const step::UserConversion&, const tsh::ValueType<>&, Box<Expr> from
		) {
			// @TODO: #3656 Call the conversion function once anything decides on one.
			failNotImplemented(ctx, "User defined conversions are not supported yet.", *from);
		}

		/**
		 * @brief Performs one step @p coercion_step of a coercion.
		 */
		Box<Expr> applyStep(query::Context& ctx, const CoercionStep& coercion_step, Box<Expr> from) {
			return VISIT(coercion_step.kind, kind, {
				return applyStep(ctx, kind, coercion_step.result, std::move(from));
			});
		}

		/**
		 * @brief Performs every step of @p node on @p from, in order.
		 */
		Box<Expr> applyNode(query::Context& ctx, const CoercionNode& node, Box<Expr> from) {
			CORE_ASSERT(
				from->expression_type.getValueType() == node.source,
				base::strConcat(
					"A coercion node of `",
					node.source.toString(),
					"` is carried out on an expression of type `",
					from->expression_type.getValueType().toString(),
					"`."
				)
			);

			for (const CoercionStep& coercion_step: node.steps)
				from = applyStep(ctx, coercion_step, std::move(from));
			return from;
		}
	}

	bool isNumericLiteralExpr(const code::Expr& expr) {
		using code::BuiltinBinary;
		using code::BuiltinUnary;

		if (dynamic_cast<const code::LiteralNumericExpr*>(&expr) != nullptr) return true;

		if (const auto* unary = dynamic_cast<const code::UnaryOperatorExpr*>(&expr)) {
			switch (unary->operation) {
			case BuiltinUnary::IntegerNegation:
			case BuiltinUnary::FloatNegation:
			case BuiltinUnary::IntegerBitNot:
				return isNumericLiteralExpr(*unary->expr);
			default:
				return false;
			}
		}

		const auto* binary = dynamic_cast<const code::BinaryOperatorExpr*>(&expr);
		if (binary == nullptr) return false;
		switch (binary->operation) {
		case BuiltinBinary::IntegerAdd:
		case BuiltinBinary::IntegerSub:
		case BuiltinBinary::IntegerMul:
		case BuiltinBinary::IntegerDiv:
		case BuiltinBinary::IntegerMod:
		case BuiltinBinary::IntegerBitAnd:
		case BuiltinBinary::IntegerBitOr:
		case BuiltinBinary::IntegerBitXor:
		case BuiltinBinary::IntegerShl:
		case BuiltinBinary::IntegerShr:
		case BuiltinBinary::FloatAdd:
		case BuiltinBinary::FloatSub:
		case BuiltinBinary::FloatMul:
		case BuiltinBinary::FloatDiv:
		case BuiltinBinary::FloatMod:
			return isNumericLiteralExpr(*binary->lhs) && isNumericLiteralExpr(*binary->rhs);
		default:
			return false;
		}
	}

	Coercion coercionOf(
		query::Context&         ctx,
		const CRef<Expr>        from,
		const tsh::ValueType<>& target,
		const HandOverKind      kind,
		const CoercionMode      mode
	) {
		const ValueSource source = [&] {
			ValueSource value = valueSourceOf(from);

			// A value built out of parts is a temporary, so there is nothing to consume in it as a
			// whole. Its parts are handed over into it either way.
			if (kind == HandOverKind::Regular || value.isBuiltOutOfParts()) return value;
			return ValueSource::singleValueSource(tsh::coercions::consumed(from->expression_type));
		}();

		Coercion coercion = tsh::coercions::coercionOf(ctx, source, target, mode);
		if (coercion.isValid()) return coercion;

		// A numeric literal converts into any numeric type of the same kind its value fits into,
		// like `var a: u8 = 200;`.
		if (auto narrowing = literalNarrowing(ctx, from, target))
			return std::move(narrowing.value());
		return coercion;
	}

	Coercion coercionToMeta(query::Context& ctx, const CRef<Expr> from) {
		return coercionOf(ctx, from, tsh::ValueType<>::direct(tsh::getMetaType()));
	}

	query::QResult<Coercion> validCoercionOf(
		query::Context&                     ctx,
		const CRef<Expr>                    from,
		const tsh::ValueType<>&             target,
		const dia::StablePosition           source_position,
		base::Optional<dia::StablePosition> coercion_expects_pos,
		const CoercionErrorOverrides&       error_overrides,
		const HandOverKind                  kind
	) {
		Coercion coercion = coercionOf(ctx, from, target, kind);
		if (coercion.isValid()) return coercion;

		logCoercionFailure(ctx, coercion, source_position, coercion_expects_pos, error_overrides);
		return query::Failed();
	}

	query::QResult<Coercion> validCoercionOf(
		query::Context&                     ctx,
		const ValueSource&                  from,
		const tsh::ValueType<>&             target,
		const dia::StablePosition           source_position,
		base::Optional<dia::StablePosition> coercion_expects_pos,
		const CoercionErrorOverrides&       error_overrides
	) {
		Coercion coercion = coercionOf(ctx, from, target);
		if (coercion.isValid()) return coercion;

		logCoercionFailure(ctx, coercion, source_position, coercion_expects_pos, error_overrides);
		return query::Failed();
	}

	Box<Expr> applyCoercion(query::Context& ctx, const Coercion& coercion, Box<Expr> from) {
		const auto describe = [&] {
			std::ostringstream out;
			coercion.debugPrint(out);
			return out.str();
		};

		CORE_ASSERT(
			coercion.isValid(), base::strConcat("Carrying out a refused coercion: ", describe())
		);
		CORE_ASSERT(
			coercion.getSource().getValueType() == from->expression_type.getValueType(),
			base::strConcat(
				"Carrying out a coercion on an expression it was not decided for: ", describe()
			)
		);

		auto result = applyNode(ctx, coercion.getRoot(), std::move(from));
		CORE_ASSERT(
			result->expression_type.getValueType() == coercion.getTarget(),
			"Coercion did not produce the expected target type"
		);
		return result;
	}

	BoxOrCRef<Expr> applyCoercionFromRef(
		query::Context& ctx, const Coercion& coercion, CRef<Expr> from
	) {
		if (coercion.isNoOp()) return from;
		return applyCoercion(ctx, coercion, from->clone());
	}

	Box<Expr> buildZeroCheck(query::Context& ctx, Box<Expr> value) {
		const auto              origin = value->origin.generatedFrom();
		const tsh::AbstractType type   = value->expression_type.getType();

		switch (type.getKind()) {
		case tsh::Kind::Integral:
		case tsh::Kind::Float: {
			auto zero = numeric_value::NumericValue::createOfType(type).expect(
				"A zero fits into every numeric type."
			);
			const BuiltinBinary not_equal = type.getKind() == tsh::Kind::Float
			                                  ? BuiltinBinary::FloatNeq
			                                  : BuiltinBinary::IntegerNeq;

			return makeBox<BinaryOperatorExpr>(
				ctx,
				origin,
				not_equal,
				std::move(value),
				makeBox<LiteralNumericExpr>(ctx, generatedOrigin(), zero)
			);
		}
		case tsh::Kind::Byte:
		case tsh::Kind::Char: {
			// There is no literal of either to compare against, so they are compared as the
			// unsigned integer of the same width. Both are 8 bits wide.
			const auto as_integer = tsh::ValueType<>::direct(
				tsh::getIntegralType(ctx, 8, tsh::IntegralAbstractType::Signedness::Unsigned)
			);
			return buildZeroCheck(ctx, makeBox<CastExpr>(ctx, origin, std::move(value), as_integer));
		}
		default:
			failNotImplemented(
				ctx,
				base::strConcat(
					"Checking a value of type `",
					value->expression_type.getValueType().sourceTypeName(ctx),
					"` against zero is not supported yet."
				),
				*value
			);
		}

		CORE_UNREACHABLE();
	}

	query::QResult<Box<Expr>> coerceFromBox(
		query::Context&                     ctx,
		Box<Expr>                           expr,
		const tsh::ValueType<>&             expected_type,
		const dia::StablePosition           source_position,
		base::Optional<dia::StablePosition> coercion_expects_pos,
		const CoercionErrorOverrides&       error_overrides
	) {
		UNPACK_QRESULT(
			const Coercion coercion =,
			validCoercionOf(
				ctx, expr.ref(), expected_type, source_position, coercion_expects_pos, error_overrides
			)
		);
		return applyCoercion(ctx, coercion, std::move(expr));
	}
}
