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

		const auto degrade_all = [&](const std::vector<ValueType<>>& parts) {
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
				{ .components = degrade_all(of.as<TupleAbstractType>().getComponents()) }
			));
		case Kind::Variant: {
			const auto variant = of.as<VariantAbstractType>();
			if (variant.representsOptionalType())
				return type.withType(ctx.query<QueryOptionalType>(
					{ .value_type = withReadOnlyRefs(ctx, variant.getOptionalValueType()) }
				));
			return type.withType(ctx.query<QueryVariantType>(
				{ .underlying_types = degrade_all(variant.getUnderlyingTypes()) }
			));
		}
		default:
			// Pointers are shallow, classes can't be changes and nothing else holds a reference.
			return type;
		}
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
		   and value.getValueType().copyCarriesRefMut(ctx);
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
