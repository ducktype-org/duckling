// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "read_only_view.hpp"

#include "queries/types.hpp"
#include "types.hpp"

#include <base/except/exceptions.hpp>

#include <query_framework/context/context.hpp>

#include <ranges>
#include <vector>

namespace compiler::tsh {
	ValueType<> withReadOnlyRefs(query::Context& ctx, const ValueType<>& type) {
		if (type.getRefKind() == ReferenceKind::Ref)
			return ValueType<>::ref(type.getType(), ViewAccess::ReadOnly);

		const auto strip_all = [&](const std::vector<ValueType<>>& parts) {
			return parts | std::views::transform([&](const ValueType<>& part) {
					   return withReadOnlyRefs(ctx, part);
				   })
			     | std::ranges::to<std::vector>();
		};

		const AbstractType of = type.getType();
		switch (of.getKind()) {
		case Kind::StaticArray: {
			const auto array = of.as<StaticArrayAbstractType>();
			return type.withType(ctx.query<QueryStaticArrayType>(
				{ .element_type = withReadOnlyRefs(ctx, array.getElementType()),
				  .size         = array.getSize() }
			));
		}
		case Kind::Tuple:
			return type.withType(ctx.query<QueryTupleType>(
				{ .components = strip_all(of.as<TupleAbstractType>().getComponents()) }
			));
		case Kind::Variant: {
			const auto variant = of.as<VariantAbstractType>();
			if (variant.representsOptionalType())
				return type.withType(ctx.query<QueryOptionalType>(
					{ .value_type = withReadOnlyRefs(ctx, variant.getOptionalValueType()) }
				));
			return type.withType(ctx.query<QueryVariantType>(
				{ .underlying_types = strip_all(variant.getUnderlyingTypes()) }
			));
		}
		case Kind::Slice: {
			const auto slice = of.as<SliceAbstractType>();
			return type.withType(ctx.query<QuerySliceType>({ .pointee = slice.getElementType(),
			                                                 .access  = ViewAccess::ReadOnly }));
		}
		default:
			// Pointers are shallow, classes can't be changed and nothing else holds a reference.
			return type;
		}
	}

	ValueType<> withReadOnlyViews(query::Context& ctx, const ValueType<>& type) {
		const auto strip = [&](const ValueType<>& part) { return withReadOnlyViews(ctx, part); };
		const auto strip_all = [&](const std::vector<ValueType<>>& parts) {
			return parts | std::views::transform(strip) | std::ranges::to<std::vector>();
		};
		constexpr auto READ_ONLY = ViewAccess::ReadOnly;

		const AbstractType abstract_type = [&]() -> AbstractType {
			const AbstractType of = type.getType();
			switch (of.getKind()) {
			case Kind::RawPointer:
				return getRawPointerType(READ_ONLY);
			case Kind::Pointer:
				return ctx.query<QueryPointerType>(
					{ .pointee = strip(of.as<PointerAbstractType>().getPointee()),
					  .access  = READ_ONLY }
				);
			case Kind::ManyPointer:
				return ctx.query<QueryManyPointerType>({
					.pointee = strip(of.as<ManyPointerAbstractType>().getPointee()),
					.access  = READ_ONLY,
				});
			case Kind::CPointer:
				return ctx.query<QueryCPointerType>({
					.pointee = strip(of.as<CPointerAbstractType>().getPointee()),
					.access  = READ_ONLY,
				});
			case Kind::Slice:
				return ctx.query<QuerySliceType>({
					.pointee = strip(of.as<SliceAbstractType>().getElementType()),
					.access  = READ_ONLY,
				});
			case Kind::StaticArray: {
				const auto array = of.as<StaticArrayAbstractType>();
				return ctx.query<QueryStaticArrayType>(
					{ .element_type = strip(array.getElementType()), .size = array.getSize() }
				);
			}
			case Kind::Tuple:
				return ctx.query<QueryTupleType>(
					{ .components = strip_all(of.as<TupleAbstractType>().getComponents()) }
				);
			case Kind::Variant: {
				const auto variant = of.as<VariantAbstractType>();
				if (variant.representsOptionalType())
					return ctx.query<QueryOptionalType>(
						{ .value_type = strip(variant.getOptionalValueType()) }
					);
				return ctx.query<QueryVariantType>({ .underlying_types
				                                     = strip_all(variant.getUnderlyingTypes()) });
			}
			case Kind::Function: {
				const auto function = of.as<FunctionAbstractType>();
				return ctx.query<QueryFunctionType>({
					.parameter_types = strip_all(function.getParameterTypes()),
					.result_type     = strip(function.getResultType()),
					.pure            = function.isPure(),
					.kind            = function.getFunctionKind(),
				});
			}
			default:
				return of;
			}
		}();

		if (type.getRefKind() == ReferenceKind::Ref)
			return ValueType<>::ref(abstract_type, READ_ONLY);
		return type.withType(abstract_type);
	}

	ExpressionType<> placeExpressionType(
		query::Context& ctx, const ValueType<>& type, const ValueCategory& category
	) {
		// If it's not behind a read-only view nothing changes.
		if (category.getPlaceAccess() != PlaceAccess::BehindReadOnlyView) return { type, category };
		// Otherwise degrade the access rights.
		return { withReadOnlyRefs(ctx, type), category };
	}

	bool copiesWriteAccessFromRef(query::Context& ctx, const ExpressionType<>& value) {
		// We only care when we copy from behind a read-only reference.
		return value.getValueCategory().getPlaceAccess() == PlaceAccess::BehindReadOnlyView
		   and value.getValueType().copyCarriesRefSliceMut(ctx);
	}

	ExpressionType<> dereferencedExpressionType(
		query::Context& ctx, const ExpressionType<>& reference
	) {
		const ValueType<>& type         = reference.getValueType();
		const PlaceAccess  place_access = [&] {
			switch (type.getRefKind()) {
			// A box owns its content, so the content is as writable as the box.
			case ReferenceKind::Box:
				return reference.getValueCategory().getPlaceAccess();
			// Whether the reference was declared with `var` or `let` makes no difference, as it
			// dictates the mutability of the place which stores the reference itself.
			case ReferenceKind::Ref:
				return placeAccessThroughView(type.getViewAccess().value());
			// Now we know we dereference a pointer.
			case ReferenceKind::Direct:
				return placeAccessThroughView(pointerViewAccess(type.getType()).value());
			}
			CORE_UNREACHABLE();
		}();

		return placeExpressionType(
			ctx,
			type.getPointeeValueType(),
			ValueCategory(PrimaryCategory::Dereferenced).withPlaceAccess(place_access)
		);
	}
}
