// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <abi/type_system/type.hpp>
#include <helios/tsh/kind.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <tsl/c_abi_converter.hpp>
#include <tsl/c_abi_target.hpp>

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/standard_query/query_cache_macros.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace compiler::tsl {

	namespace ats = abi::types;

	namespace {

		CAbiConversionResult fail(std::string reason) { return std::unexpected(std::move(reason)); }

		CAbiConversionResult ok(ats::AbiType type) {
			return CAbiConversionResult{ std::move(type) };
		}

		CAbiConversionResult convertIntegral(tsh::IntegralAbstractType integral) {
			const usize width = usize(integral.getSize());
			if (width != 8 && width != 16 && width != 32 && width != 64)
				return fail(
					base::strConcat("unsupported integer width ", std::to_string(width), " bits")
				);
			const bool is_signed
			    = integral.getSignedness() == tsh::IntegralAbstractType::Signedness::Signed;
			return ok(ats::intType(width, is_signed));
		}

		CAbiConversionResult convertFloat(tsh::FloatAbstractType flt) {
			const usize width = usize(flt.getSize());
			// A float is C-compatible iff the target lists its width: the IEEE
			// formats everywhere, the x87 80-bit extended only on x87 targets.
			if (!compilerTargetABI().data_layout.float_layouts.contains(width))
				return fail(
					base::strConcat(
						"floating-point width ",
						std::to_string(width),
						" bits is not representable on the target ABI"
					)
				);
			return ok(ats::floatType(width));
		}

		CAbiConversionResult convertStaticArray(
			tsh::StaticArrayAbstractType array, query::Context& ctx
		) {
			if (array.getSize() == 0) return fail("zero-length array");

			const auto& element_conv
			    = ctx.query<QueryCAbiTypeOf>(array.getElementType())->valueOrThrow();
			if (!element_conv.has_value())
				return fail(base::strConcat("array element rejected: ", element_conv.error()));

			// Borrow the element's cached conversion instead of cloning it.
			return ok(
				ats::arrayType(base::CRef<ats::AbiType>(&element_conv.value()), array.getSize())
			);
		}

		CAbiConversionResult convertClass(tsh::ClassAbstractType class_type, query::Context& ctx) {
			if (not v_matches(class_type.getABI(ctx), helios::CAbi))
				return fail("nested non-extern(\"C\") class");

			// Convert the fields to their C-ABI types and return them as a struct,
			// borrowing each field's cached conversion (no clone).
			std::vector<ats::AbiTypePtr> fields;
			for (const auto& element: class_type.getInterface(ctx)->getElements()) {
				if (!element.isField()) continue;
				const auto& conversion
				    = ctx.query<QueryCAbiTypeOf>(element.getType(ctx))->valueOrThrow();
				if (!conversion.has_value())
					return fail(
						base::strConcat(
							"field `",
							helios::name(element.getSymbol()),
							"` rejected: ",
							conversion.error()
						)
					);
				fields.emplace_back(base::CRef<ats::AbiType>(&conversion.value()));
			}
			if (fields.empty()) return fail("class with no fields has zero size in C ABI");

			return ok(ats::structType(std::move(fields)));
		}

		/**
		 * @brief Checks if a `cpr <target>` <target> is a C-friendly type. Avoids query cycle on
		 * classes. We are not 100% sure we want this behaviour, may change in the future.
		 */
		CAbiConversionResult checkPointee(tsh::ValueType<> pointee, query::Context& ctx) {
			if (pointee.getRefKind() != tsh::ReferenceKind::Direct)
				return fail("pointee is a reference");

			const tsh::AbstractType type = pointee.getType();
			switch (type.getKind()) {
			case tsh::Kind::Class:
				if (not v_matches(tsh::ClassAbstractType(type).getABI(ctx), helios::CAbi))
					return fail("pointee is a non-extern(\"C\") class");
				return ok(ats::pointerType());
			case tsh::Kind::StaticArray:
				return checkPointee(tsh::StaticArrayAbstractType(type).getElementType(), ctx);
			case tsh::Kind::CPointer:
				return checkPointee(tsh::CPointerAbstractType(type).getPointee(), ctx);
			default:
				break;
			}

			const auto& conversion = ctx.query<QueryCAbiTypeOf>(pointee)->valueOrThrow();
			if (not conversion.has_value())
				return fail(base::strConcat("pointee rejected: ", conversion.error()));
			return ok(ats::pointerType());
		}
	}

	struct IMPLEMENT_QUERY(QueryCAbiTypeOf, query::QResult<CAbiConversionResult>) {
		static auto provide(Context& ctx, const QKey& key) -> PResult {
			using tsh::Kind;
			using tsh::ReferenceKind;

			switch (key.getRefKind()) {
			case ReferenceKind::Box:
				return fail("owning reference (Box)");
			case ReferenceKind::Ref:
				return fail("borrowed reference (Ref)");
			case ReferenceKind::Direct:
				break;
			}

			const tsh::AbstractType abstract = key.getType();
			switch (abstract.getKind()) {
			case Kind::Integral:
				return convertIntegral(tsh::IntegralAbstractType(abstract));
			case Kind::Byte:
				return ok(ats::intType(8, false));
			case Kind::RawPointer:
				return fail("raw pointer is not C-compatible; use `cptr T`");
			case Kind::CPointer:
				return checkPointee(tsh::CPointerAbstractType(abstract).getPointee(), ctx);
			case Kind::StaticArray:
				return convertStaticArray(tsh::StaticArrayAbstractType(abstract), ctx);
			case Kind::Class:
				return convertClass(tsh::ClassAbstractType(abstract), ctx);
			case Kind::Pointer:
				return fail("typed pointer is not C-compatible; use `cptr T`");
			case Kind::ManyPointer:
				return fail("many-pointer is not C-compatible; use `cptr T`");
			case Kind::Tuple:
				return fail("tuples are not C-compatible");
			case Kind::Variant:
				return fail("variants are not C-compatible");
			case Kind::Float:
				return convertFloat(tsh::FloatAbstractType(abstract));
			case Kind::Bool:
				return ok(ats::boolType());
			case Kind::Char:
				return ok(ats::charType());
			case Kind::Function:
				return fail("function types are not C-compatible");
			case Kind::Unit:
				return fail("zero size types are not C-compatible");
			case Kind::Void:
				return fail("`void` cannot appear as a field type");
			case Kind::Meta:
				return fail("meta-type cannot appear as a field type");
			case Kind::Namespace:
			case Kind::Module:
			case Kind::Import:
			case Kind::TypeTemplate:
			case Kind::TemplateDeductionPlaceholder:
				return fail("non-runtime type cannot appear as a field type");
			case tsh::Kind::Slice:
				return fail("`slice` is not C-compatible");
			default:
				CORE_UNREACHABLE();
			}
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryCAbiTypeOf)

}
