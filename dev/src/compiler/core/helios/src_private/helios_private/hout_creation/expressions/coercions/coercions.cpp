// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "coercions.hpp"

#include <ctv/numeric_value.hpp>
#include <helios/hout/elements/expr.hpp>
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
		 * @brief The value of the numeric literal @p from converted into @p target, if @p from is
		 * a numeric literal of another numeric type of the same kind and its value fits into
		 * @p target. An integer literal only converts into an integer type, a floating-point
		 * literal only into a floating-point type.
		 */
		base::Optional<numeric_value::NumericValue> narrowedLiteralValue(
			const CRef<Expr> from, const tsh::ValueType<>& target
		) {
			const auto* literal = dynamic_cast<const LiteralNumericExpr*>(from.get());
			if (literal == nullptr || target.getRefKind() != tsh::ReferenceKind::Direct) return {};

			const tsh::ValueType<> source = from->expression_type.getValueType();
			if (source.getRefKind() != tsh::ReferenceKind::Direct) return {};

			const tsh::Kind kind = source.getType().getKind();
			if (kind != tsh::Kind::Integral && kind != tsh::Kind::Float) return {};
			if (target.getType().getKind() != kind || source.getType() == target.getType())
				return {};

			// A floating-point literal is rounded to the nearest value of the narrower type, like
			// `var x: f32 = 0.1;`. It only has to be in its range.
			const auto as_f64 = literal->value.get<f64>();
			if (as_f64.has_value()
			    && usize(tsh::FloatAbstractType{ target.getType() }.getSize()) == 32) {
				const f64 value = as_f64.value();
				if (std::isfinite(value) && std::abs(value) > std::numeric_limits<f32>::max())
					return {};
				return numeric_value::NumericValue(static_cast<f32>(value));
			}

			return literal->value.castTo(target.getType());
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
			// A numeric literal is converted at compile time, so it stays a literal.
			if (auto narrowed = narrowedLiteralValue(from.ref(), result))
				return makeBox<LiteralNumericExpr>(ctx, from->origin, narrowed.value());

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
