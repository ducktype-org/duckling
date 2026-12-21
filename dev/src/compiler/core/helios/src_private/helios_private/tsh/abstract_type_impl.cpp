// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "abstract_type_impl.hpp"

#include "queries.hpp"

#include <helios/symbols/lang_primitives.hpp>
#include <helios/symbols/query_type_of_symbol.hpp>
#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/symbols/symbol_abi.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/read_only_view.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios_private/hout_creation/definition_generation/comparison_methods.hpp>
#include <helios_private/hout_creation/definition_generation/copy_constructors.hpp>
#include <helios_private/hout_creation/definition_generation/default_destructors.hpp>
#include <helios_private/hout_creation/definition_generation/length_methods.hpp>
#include <helios_private/hout_creation/definition_generation/to_hash_methods.hpp>
#include <helios_private/hout_creation/definition_generation/to_string_methods.hpp>
#include <helios_private/symbols/generated_symbol_data.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/collections/optional.hpp>
#include <base/str/str_utils.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <ranges>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace compiler::tsh {
	namespace {
		bool supportsComparison(
			query::Context&                             ctx,
			AbstractType                                type,
			CRef<TypeInterface>                         declared,
			const helios::defgen::ComparisonMethodInfo& comparison
		);

		/**
		 * @brief Whether a field of type @p field_type can be compared with @p comparison by a
		 * generated comparison. A tuple or a class field can, when its interface has the operator,
		 * which may be user-defined.
		 */
		bool fieldSupportsComparison(
			query::Context&                             ctx,
			const AbstractType                          field_type,
			const helios::defgen::ComparisonMethodInfo& comparison
		) {
			if (not field_type.carriesInformation(ctx)) return true;
			if (field_type.getKind() == Kind::Tuple || field_type.getKind() == Kind::Class)
				return field_type.getInterface(ctx)
				    ->getSpecialElement(comparison.special_kind)
				    .has_value();
			// Only tuples and classes need their declared interface.
			static const TypeInterface no_fields{};
			return supportsComparison(ctx, field_type, &no_fields, comparison);
		}

		/**
		 * @brief Whether the compiler can generate the comparison operator @p comparison for
		 * @p type. A tuple or a class supports it when all of its fields which carry information
		 * do.
		 * @param declared The declared interface of @p type, which holds the fields of a tuple or
		 * a class. Its full interface is the one being built when this is called.
		 * @TODO: #4033 Remove or simplify once we generate comparisons for (almost) all types.
		 */
		bool supportsComparison(
			query::Context&                             ctx,
			const AbstractType                          type,
			const CRef<TypeInterface>                   declared,
			const helios::defgen::ComparisonMethodInfo& comparison
		) {
			using enum Kind;
			switch (type.getKind()) {
			case Unit:
			case Void:
			case Byte:
			case Bool:
			case Char:
			case Integral:
			case Float:
			case RawPointer:
			case Pointer:
			case ManyPointer:
			case CPointer:
				return true;
			case Meta:
				return comparison.kind == helios::defgen::ComparisonKind::Equal
				    || comparison.kind == helios::defgen::ComparisonKind::NotEqual;
			case Tuple:
			case Class:
				return std::ranges::all_of(
					declared->getFieldsView(), [&](const InterfaceElement& field) {
						return fieldSupportsComparison(
							ctx, field.getType(ctx).getType(), comparison
						);
					}
				);
			// @TODO: #4033 Generate the comparison operators for the remaining kinds of types.
			case Slice:
			case Function:
			case StaticArray:
			case Variant:
			case TypeTemplate:
			case TemplateDeductionPlaceholder:
			case Namespace:
			case Module:
			case Import:
				return false;
			case COUNT:
				CORE_UNREACHABLE();
			}
			CORE_UNREACHABLE();
		}

		/**
		 * @brief Gets the default interface for a type, i.e. the methods which should be defined for
		 * every type, such as `toString`.
		 * @param ctx Query context for generating symbols.
		 * @param type The type for which to get the default interface, needed e.g. for method types.
		 * @param declared The interface declared by the type itself, e.g. its fields.
		 * @return The default interface for the given type.
		 */
		TypeInterface getDefaultTypeInterfaceForType(
			query::Context& ctx, const AbstractType type, const CRef<TypeInterface> declared
		) {
			using helios::defgen::COMPARISON_METHODS;
			using helios::defgen::generatedComparisonSymForType;
			using helios::defgen::generatedCopyConstructorSymForType;
			using helios::defgen::generatedDestructSymForType;
			using helios::defgen::generatedToHashSymForType;
			using helios::defgen::generatedToStringSymForType;
			using helios::defgen::isHashingPresent;

			// A function has no members yet, not even the generated ones: generating them for
			// a function type is not supported.
			if (type.getKind() == Kind::Namespace or type.getKind() == Kind::Module
			    or type.getKind() == Kind::Function)
				return {};

			// The generated `toString` returns a `String`, which lives in `core.containers`. It
			// only exists when a standard library is available, so skip it otherwise (e.g. no-std
			// builds) — resolving its type would fail to find the `String` language primitive.
			const bool string_type_present = isStringTypePresent(ctx);
			// Likewise, the generated `toHash` is built from the hashing primitives of the
			// standard library, so it only exists when they are available.
			const bool hashing_present = isHashingPresent(ctx);

			// @TODO: #1956 Methods don't work for zero-sized types yet, due to taking ref to self
			if (not type.carriesInformation(ctx)) {
				if (type.getKind() != Kind::Unit) return {};
				// The unit type has `toString` and `toHash` methods, even though it doesn't carry
				// information, because it is a simple type and it's passed by value.
				std::vector<InterfaceElement> unit_elements;
				if (string_type_present) {
					unit_elements.emplace_back(
						generatedToStringSymForType(ctx, type),
						type,
						0,
						InterfaceElement::InterfaceElementKind::Method,
						MemberVisibility::Public,
						MemberSpecialKind::ToString
					);
				}
				if (hashing_present) {
					unit_elements.emplace_back(
						generatedToHashSymForType(ctx, type),
						type,
						0,
						InterfaceElement::InterfaceElementKind::Method,
						MemberVisibility::Public,
						MemberSpecialKind::ToHash
					);
				}
				return TypeInterface(unit_elements);
			}

			std::vector<InterfaceElement> elements;

			// Every type has a `toString` method (when a standard library provides `String`).
			if (string_type_present) {
				elements.emplace_back(
					generatedToStringSymForType(ctx, type),
					type,
					0,
					InterfaceElement::InterfaceElementKind::Method,
					MemberVisibility::Public,
					MemberSpecialKind::ToString
				);
			}

			// Every type has a `toHash` method (when a standard library provides the hashing
			// primitives).
			if (hashing_present) {
				elements.emplace_back(
					generatedToHashSymForType(ctx, type),
					type,
					0,
					InterfaceElement::InterfaceElementKind::Method,
					MemberVisibility::Public,
					MemberSpecialKind::ToHash
				);
			}

			// The comparison operators the compiler can generate for this type.
			for (const auto& comparison: COMPARISON_METHODS) {
				if (not supportsComparison(ctx, type, declared, comparison)) continue;
				elements.emplace_back(
					generatedComparisonSymForType(ctx, type, comparison.kind),
					type,
					0,
					InterfaceElement::InterfaceElementKind::Method,
					MemberVisibility::Public,
					comparison.special_kind
				);
			}

			if (not type.isTriviallyDestructible(ctx)) {
				elements.emplace_back(
					generatedDestructSymForType(ctx, type),
					type,
					0,
					InterfaceElement::InterfaceElementKind::Method,
					MemberVisibility::Public,
					MemberSpecialKind::Destructor
				);
			}

			// A trivially copyable type is copied by copying its bytes, so it needs no copy
			// constructor. A type that declares its own one keeps it, because the declared
			// interface wins over the default one for every special kind.
			if (not type.isTriviallyCopyable(ctx)) {
				elements.emplace_back(
					generatedCopyConstructorSymForType(ctx, type),
					type,
					0,
					InterfaceElement::InterfaceElementKind::StaticMethod,
					MemberVisibility::Public,
					MemberSpecialKind::CopyConstructor
				);
			}

			return TypeInterface(elements);
		}

		/**
		 * @brief Creates a human-readable string representation of a vector of ValueTypes.
		 * @param types Vector of ValueTypes to stringify.
		 * @return A human-readable string representing a sequence of ValueTypes.
		 */
		std::string stringifyTypeVector(const std::vector<ValueType<>>& types) {
			std::stringstream res;
			res << "(";
			if (!types.empty()) res << types[0].toString();
			for (const auto& type: types | std::views::drop(1)) res << ", " << type.toString();
			res << ")";

			return res.str();
		}
	}

	/**
	 * Internal query for caching type interfaces.
	 */
	DECLARE_QUERY(QueryTypeInterface, AbstractType, CRef<query::QResult<TypeInterface>>, ({}));

	CRef<TypeInterface> AbstractTypeImpl::getInterface(query::Context& ctx) const {
		return &getInterfaceResult(ctx)->valueOrThrow();
	}

	CRef<query::QResult<TypeInterface>> AbstractTypeImpl::getInterfaceResult(
		query::Context& ctx
	) const {
		return ctx.query<QueryTypeInterface>(AbstractType(this));
	}

	bool AbstractTypeImpl::isSimple() const {
		using enum Kind;
		switch (this->getKind()) {
		case Unit:
		case Void:
		case Bool:
		case Char:
		case Byte:
		case Integral:
		case Float:
		case Pointer:
		case ManyPointer:
		case CPointer:
		case RawPointer:
		case Slice:
		case Meta:
			return true;
		default:
			return false;
		}
	}

	struct IMPLEMENT_QUERY(QueryTypeInterface, query::QResult<TypeInterface>) {
		/**
		 * Combines the default interface with the declared one (by the user).
		 * It doesn't add the elements with special kind already existing.
		 */
		static TypeInterface addDefaultInterface(
			Context& ctx, CRef<TypeInterface> declared, const QKey key
		) {
			std::vector<InterfaceElement>         new_elements;
			std::unordered_set<MemberSpecialKind> declared_specials;
			for (auto& elem: declared->getElements()) {
				new_elements.push_back(elem);
				if (elem.specialKind() != MemberSpecialKind::None)
					declared_specials.insert(elem.specialKind());
			}

			const TypeInterface default_interface
			    = getDefaultTypeInterfaceForType(ctx, key, declared);
			for (auto& elem: default_interface.getElements()) {
				if (elem.specialKind() != MemberSpecialKind::None
				    && declared_specials.contains(elem.specialKind()))
					continue;
				new_elements.push_back(elem);
			}
			return TypeInterface(new_elements);
		}

		static auto provide(Context& ctx, const QKey key) -> PResult {
			return addDefaultInterface(ctx, key.getPimpl()->getDeclaredInterface(ctx), key);
		}

		QUERY_AUTO_CACHE_CREF
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(QueryTypeInterface)

	CRef<TypeInterface> UnitAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	TupleAbstractTypeImpl::TupleAbstractTypeImpl(std::vector<ValueType<>> components):
		  components(std::move(components)) {
		representation = "Tuple" + stringifyTypeVector(this->components);
	}

	FunctionAbstractTypeImpl::FunctionAbstractTypeImpl(
		std::vector<ValueType<>> parameter_types,
		const ValueType<>        result_type,
		const bool               pure,
		const FunctionKind       function_kind
	):
		  parameter_types(std::move(parameter_types)),
		  result_type(result_type),
		  pure(pure),
		  function_kind(function_kind) {
		if (function_kind == FunctionKind::TypeOperator) {
			representation = "typeoperator";
			return;
		}
		representation = (function_kind == FunctionKind::Closure ? "" : "Function ")
		               + stringifyTypeVector(this->parameter_types) + " -> ("
		               + result_type.toString() + ")";
	}

	VariantAbstractTypeImpl::VariantAbstractTypeImpl(
		query::Context&                 ctx,
		const std::vector<ValueType<>>& variant_types,
		const bool                      represents_optional
	):
		  underlying_types(variant_types),
		  represents_optional(represents_optional) {
		if (represents_optional) {
			const AbstractType none_type = helios::getOptionalNoneType(ctx).getType();
			CORE_ASSERT(
				variant_types.size() == 2 and variant_types.front().getType() != none_type
			        and variant_types.back().getType() == none_type,
				"An optional type has to consist of exactly one value type and the None type."
			);
			representation = "?" + getOptionalValueType().toString();
			return;
		}

		// Variants are unordered; canonicalize the alternative order so that the runtime tag
		// (= index into getUnderlyingTypes()) does not depend on construction order.
		// Sorting must not use queryUnstablePerfectHash: it differs between compiler
		// processes, which would make the emitted code non-deterministic.
		//
		// The order ignores the view access of the alternatives. This is needed so seeing a variant
		// with different view accesses doesn't change the alternative. For example, with
		// `toString()` alone `ref mut i32 | ref i64` would be ordered as `[ref i64, ref mut i32]`
		// and (e.g. after a coercion) `ref i32 | ref i64` would be ordered as `[ref i32, ref i64]`
		// so we would need a runtime tag change.
		std::ranges::stable_sort(underlying_types, [&](const ValueType<>& a, const ValueType<>& b) {
			return withReadOnlyViews(ctx, a).toString() < withReadOnlyViews(ctx, b).toString();
		});
		representation = "Variant " + stringifyTypeVector(underlying_types);
	}

	bool VariantAbstractTypeImpl::isTriviallyDestructible(query::Context& ctx) const {
		for (const auto& type: underlying_types)
			if (!type.isTriviallyDestructible(ctx)) return false;
		return true;
	}

	ClassAbstractTypeImpl::ClassAbstractTypeImpl(compiler::helios::SymID symbol): symbol(symbol) {
		representation       = "Class " + name(symbol).str();
		const auto& instance = compiler::helios::getSymRef(symbol)->maybe_template_instance_data;
		const auto* data
		    = instance.has_value() and instance->maybe_unbaked_template_symbol.has_value()
		        ? &*instance
		        : nullptr;
		if (data != nullptr) {
			representation
			    += "["
			     + base::strJoin(
					   data->template_arguments_symbols
			               | std::views::transform([](const compiler::helios::SymID arg) {
								 return compiler::helios::getSymRef(arg)
								     ->getGeneratedData<compiler::helios::defgen::GeneratedConstant>()
								     ->value.toString();
							 }),
					   ", "
				 )
			     + "]";
		}
	}

	CRef<compiler::helios::ClassSymbolData> ClassAbstractTypeImpl::classSymbolData(
		query::Context& ctx
	) const {
		return &ctx.query<compiler::helios::QueryClassSymbolData>(symbol)->valueOrThrow();
	}

	CRef<TypeInterface> ClassAbstractTypeImpl::getDeclaredInterface(query::Context& ctx) const {
		return &ctx.query<QueryInterfaceOfClass>(this)->valueOrThrow();
	}

	CRef<TypeInterface> VoidAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> ByteAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> BoolAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> CharAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> IntegralAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> FloatAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> RawPointerAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> PointerAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> ManyPointerAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> CPointerAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// note: we can extend interface later if needed
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> SliceAbstractTypeImpl::getDeclaredInterface(query::Context& ctx) const {
		const auto type = toAbstractType().as<SliceAbstractType>();
		return &ctx.query<QueryInterfaceOfSlice>(type)->valueOrThrow();
	}

	CRef<TypeInterface> StaticArrayAbstractTypeImpl::getDeclaredInterface(query::Context& ctx) const {
		const auto type = toAbstractType().as<StaticArrayAbstractType>();
		return &ctx.query<QueryInterfaceOfStaticArray>(type)->valueOrThrow();
	}

	CRef<TypeInterface> TupleAbstractTypeImpl::getDeclaredInterface(query::Context& ctx) const {
		return &ctx.query<QueryInterfaceOfTuple>(this)->valueOrThrow();
	}

	CRef<TypeInterface> FunctionAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// A function declares no members, so e.g. `f.x` is an ordinary missing member.
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> VariantAbstractTypeImpl::getDeclaredInterface(query::Context& ctx) const {
		if (representsOptionalType())
			return &ctx.query<QueryInterfaceOfOptional>(toAbstractType().as<VariantAbstractType>())
			            ->valueOrThrow();

		// A variant declares nothing of its own: it is reached through its alternatives, so its
		// whole interface is the default one.
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> NamespaceAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> ModuleAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		static TypeInterface empty{};
		return &empty;
	}

	bool ModuleAbstractTypeImpl::isTriviallyDestructible(query::Context&) const {
		CORE_PANIC(
			"Asked whether a module type is trivially destructible which has no sensible value "
			"yet. If needed, decide what to do about it: a module holds no state, so `true` is the "
			"likely answer."
		);
	}

	CRef<TypeInterface> MetaAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		// A type has only the default interface, so for example it can be compared as a field.
		static TypeInterface empty{};
		return &empty;
	}

	CRef<TypeInterface> ImportAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		CORE_PANIC("Import type interface does not exist (we can add it if we find a use case).");
	}

	CRef<TypeInterface> TypeTemplateAbstractTypeImpl::getDeclaredInterface(query::Context&) const {
		throw base::NotYetImplemented("Type template interface not yet implemented");
	}

	CRef<TypeInterface> TemplateDeductionPlaceholderAbstractTypeImpl::getDeclaredInterface(
		query::Context&
	) const {
		static TypeInterface empty{};
		return &empty;
	}

	base::Optional<ClassAbstractType> ClassAbstractTypeImpl::getBaseClassType(
		query::Context& ctx
	) const {
		auto& base = ctx.query<compiler::helios::QueryClassSymbolData>(symbol)->valueOrThrow().base;
		if (base.has_value()) return { ClassAbstractType(base.value()) };
		return {};
	}

	compiler::helios::SymbolABI ClassAbstractTypeImpl::getABI(query::Context& ctx) const {
		return ctx.query<compiler::helios::QuerySymbolABI>(symbol)->valueOrThrow();
	}

	std::vector<ClassAbstractType> ClassAbstractTypeImpl::getImplementedInterfaceTypes(
		query::Context& ctx
	) const {
		auto& implements
		    = ctx.query<compiler::helios::QueryClassSymbolData>(symbol)->valueOrThrow().implements;
		return { implements.begin(), implements.end() };
	}

	std::vector<compiler::helios::SymID> ClassAbstractTypeImpl::getImplementedInterfaceSymbols(
		query::Context& ctx
	) const {
		auto& implements
		    = ctx.query<compiler::helios::QueryClassSymbolData>(symbol)->valueOrThrow().implements;
		// @TODO: change cast type to InterfaceInfo when interface type is created.
		constexpr auto TRANSFORMER = [](const AbstractType& interface) {
			return ClassAbstractType(interface).getSymbol();
		};
		auto view = std::ranges::ref_view(implements) | std::views::transform(TRANSFORMER);
		return { view.begin(), view.end() };
	}

	bool ClassAbstractTypeImpl::isDefaultConstructible(query::Context& ctx) const {
		return classSymbolData(ctx)->is_default_constructible;
	}

	bool ClassAbstractTypeImpl::isTriviallyZeroInitializable(query::Context& ctx) const {
		return classSymbolData(ctx)->is_trivially_zero_initializable;
	}

	bool ClassAbstractTypeImpl::isCopyable(query::Context& ctx) const {
		return classSymbolData(ctx)->is_copyable;
	}

	bool ClassAbstractTypeImpl::isTriviallyCopyable(query::Context& ctx) const {
		return classSymbolData(ctx)->is_trivially_copyable;
	}

	bool ClassAbstractTypeImpl::copyCarriesRefSliceMut(query::Context& ctx) const {
		return classSymbolData(ctx)->copy_carries_ref_mut;
	}

	bool ClassAbstractTypeImpl::isTriviallyDestructible(query::Context& ctx) const {
		return classSymbolData(ctx)->is_trivially_destructible;
	}

	bool ClassAbstractTypeImpl::carriesInformation(query::Context& ctx) const {
		return classSymbolData(ctx)->carries_information;
	}

	bool StaticArrayAbstractTypeImpl::isTriviallyDestructible(query::Context& ctx) const {
		// Static arrays have trivial destructors if the inner type is trivially destructible or
		// they are zero sized.
		return size == 0 || element_type.getType().isTriviallyDestructible(ctx);
	}

	bool StaticArrayAbstractTypeImpl::isDefaultConstructible(query::Context& ctx) const {
		return size == 0 || element_type.isDefaultConstructible(ctx);
	}

	bool StaticArrayAbstractTypeImpl::isTriviallyZeroInitializable(query::Context& ctx) const {
		return size == 0 || element_type.isTriviallyZeroInitializable(ctx);
	}

	bool StaticArrayAbstractTypeImpl::isCopyable(query::Context& ctx) const {
		return size == 0 || element_type.isCopyable(ctx);
	}

	bool StaticArrayAbstractTypeImpl::isTriviallyCopyable(query::Context& ctx) const {
		return size == 0 || element_type.isTriviallyCopyable(ctx);
	}

	bool StaticArrayAbstractTypeImpl::copyCarriesRefSliceMut(query::Context& ctx) const {
		return size != 0 and element_type.copyCarriesRefSliceMut(ctx);
	}

	bool StaticArrayAbstractTypeImpl::carriesInformation(query::Context& ctx) const {
		// Static Arrays don't carry information if they don't contain any elements or contain
		// types that don't carry information.
		return element_type.getType().carriesInformation(ctx) && size > 0;
	}

	bool TupleAbstractTypeImpl::isTriviallyDestructible(query::Context& ctx) const {
		return std::ranges::all_of(components, [&](const auto& component) {
			return component.isTriviallyDestructible(ctx);
		});
	}

	bool TupleAbstractTypeImpl::isDefaultConstructible(query::Context& ctx) const {
		return std::ranges::all_of(components, [&](const auto& component) {
			return component.isDefaultConstructible(ctx);
		});
	}

	bool TupleAbstractTypeImpl::isTriviallyZeroInitializable(query::Context& ctx) const {
		return std::ranges::all_of(components, [&](const auto& component) {
			return component.isTriviallyZeroInitializable(ctx);
		});
	}

	bool TupleAbstractTypeImpl::isCopyable(query::Context& ctx) const {
		return std::ranges::all_of(components, [&](auto& component) {
			return component.isCopyable(ctx);
		});
	}

	bool TupleAbstractTypeImpl::isTriviallyCopyable(query::Context& ctx) const {
		return std::ranges::all_of(components, [&](auto& component) {
			return component.isTriviallyCopyable(ctx);
		});
	}

	bool TupleAbstractTypeImpl::copyCarriesRefSliceMut(query::Context& ctx) const {
		return std::ranges::any_of(components, [&](const auto& component) {
			return component.copyCarriesRefSliceMut(ctx);
		});
	}

	bool TupleAbstractTypeImpl::carriesInformation(query::Context& ctx) const {
		return std::ranges::any_of(components, [&](const auto& component) {
			return component.getRefKind() != ReferenceKind::Direct
			    || component.getType().carriesInformation(ctx);
		});
	}

	bool VariantAbstractTypeImpl::isDefaultConstructible(query::Context&) const {
		// Variant must be explicitly initialized with one of it's alternatives.
		return false;
	}

	bool VariantAbstractTypeImpl::isTriviallyZeroInitializable(query::Context&) const {
		return false;
	}

	bool VariantAbstractTypeImpl::isCopyable(query::Context& ctx) const {
		// Variant is copyable if all of it's underlying types are copyable.
		return std::ranges::all_of(underlying_types, [&](const auto& type) {
			return type.isCopyable(ctx);
		});
	}

	bool VariantAbstractTypeImpl::isTriviallyCopyable(query::Context& ctx) const {
		// Variant is trivially copyable if all of it's underlying types are trivially copyable.
		return std::ranges::all_of(underlying_types, [&](const auto& type) {
			return type.isTriviallyCopyable(ctx);
		});
	}

	bool VariantAbstractTypeImpl::copyCarriesRefSliceMut(query::Context& ctx) const {
		return std::ranges::any_of(underlying_types, [&](const auto& type) {
			return type.copyCarriesRefSliceMut(ctx);
		});
	}
}
