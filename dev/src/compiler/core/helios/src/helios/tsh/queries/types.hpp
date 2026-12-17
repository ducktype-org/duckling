// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * This file contains the queries and functions that create types.
 * Some of those functions are queries and some are simple getters,
 * the division depends mostly on whether we want a query cache or not.
 */

#pragma once

#include "../types.hpp"
#include "../value_type.hpp"

#include <base/collections/maps.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <hashing/add_to_hash.hpp>
#include <hashing/hashing_algorithms.hpp>
#include <query_framework/query_int.hpp>

#include <algorithm>

namespace compiler::tsh {
	/**
	 * @brief Simple getter to create and get the Unit type.
	 */
	UnitAbstractType getUnitType();

	/**
	 * @brief Simple getter to create and get the Void type.
	 */
	VoidAbstractType getVoidType();

	/**
	 * @brief Simple getter to create and get the Byte type.
	 */
	ByteAbstractType getByteType();

	/**
	 * @brief Simple getter to create and get the Bool type.
	 */
	BoolAbstractType getBoolType();

	/**
	 * @brief Simple getter to create and get the Char type.
	 */
	CharAbstractType getCharType();

	/**
	 * @brief Simple getter to create and get integral types.
	 */
	IntegralAbstractType getIntegralType(
		query::Context& ctx, u64 size, IntegralAbstractType::Signedness signedness
	);


	/**
	 * @brief Simple getter to create and get floating point types.
	 */
	FloatAbstractType getFloatType(query::Context& ctx, u64 size);

	/**
	 * @brief Simple getter to create and get raw pointer types.
	 */
	RawPointerAbstractType getRawPointerType(ViewAccess access);

	/**
	 * @brief Get the `String` type, i.e. the `String` class from `core.containers`.
	 * Resolved through the language-primitive lookup, so it requires a query context.
	 */
	ClassAbstractType getStringType(query::Context& ctx);

	/**
	 * @brief Checks whether the `String` type is available, i.e. whether `core.containers` (and
	 * thus a standard library) is present. Use this to guard code that would otherwise fail
	 * resolving the `String` language primitive in no-std builds.
	 */
	bool isStringTypePresent(query::Context& ctx);

	/**
	 * @brief Get the type of a slice of characters, which is used for string literals and string
	 * slices.
	 */
	SliceAbstractType getCharSliceType(query::Context& ctx);
	/**
	 * @brief Simple getter to create and get namespace type.
	 */
	NamespaceAbstractType getNamespaceType();

	/**
	 * @brief Simple getter to create and get meta type.
	 */
	MetaAbstractType getMetaType();

	/**
	 * @brief Simple getter to create and get module type.
	 */
	ModuleAbstractType getModuleType();

	/**
	 * @brief Simple getter to create and get import type.
	 */
	ImportAbstractType getImportType();

	/**
	 * @brief Key for the pointer-like types: `ptr`, `manyptr`, `cptr` and `slice`.
	 */
	struct PointerTypeKey final {
		/**
		 * @brief The type of the memory the pointer points to.
		 */
		ValueType<> pointee;

		/**
		 * @brief Whether the pointee may be written through the view.
		 */
		ViewAccess access = ViewAccess::ReadOnly;

		[[nodiscard]]
		auto operator<=>(const PointerTypeKey&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			return hashing::justHash<hashing::SHA256>(pointee, access);
		}
	};

	/**
	 * @brief Query to get a typed Pointer type.
	 *
	 * \query_thread_safe
	 */
	DECLARE_QUERY(QueryPointerType, PointerTypeKey, PointerAbstractType, ({ .uses_qresult = false }))

	/**
	 * @brief Query to get a typed many pointer type.
	 *
	 * \query_thread_safe
	 */
	DECLARE_QUERY(
		QueryManyPointerType, PointerTypeKey, ManyPointerAbstractType, ({ .uses_qresult = false })
	)

	/**
	 * @brief Query to get a typed C pointer type.
	 *
	 * \query_thread_safe
	 */
	DECLARE_QUERY(
		QueryCPointerType, PointerTypeKey, CPointerAbstractType, ({ .uses_qresult = false })
	)


	/**
	 * @brief Query to get a slice type.
	 *
	 * \query_thread_safe
	 */
	DECLARE_QUERY(QuerySliceType, PointerTypeKey, SliceAbstractType, ({ .uses_qresult = false }))

	/**
	 * @brief Key for QueryStaticArrayType.
	 */
	struct KeyFor_QueryStaticArrayType final {
		/**
		 * @brief The type of the elements in the array.
		 */
		ValueType<> element_type;

		/**
		 * @brief The compile-time constant size of the array.
		 */
		usize size;

		[[nodiscard]]
		auto operator<=>(const KeyFor_QueryStaticArrayType&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			return hashing::justHash<hashing::SHA256>(element_type, size);
		}
	};


	/**
	 * @brief Query to get the StaticArray type.
	 * The AbstractType of the elements and their count is given as a key.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryStaticArrayType,
		KeyFor_QueryStaticArrayType,
		StaticArrayAbstractType,
		({ .uses_qresult = false })
	)

	/**
	 * @brief Key for QueryTupleType.
	 */
	struct KeyFor_QueryTupleType final {
		std::vector<ValueType<>> components;

		[[nodiscard]]
		auto operator<=>(const KeyFor_QueryTupleType&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			hashing::SHA256 hasher{};
			// Note that tuple components are ordered.
			for (const auto& component: components) addToHash(hasher, component);
			return hasher.finalize();
		}
	};

	/**
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryTupleType, KeyFor_QueryTupleType, TupleAbstractType, ({ .uses_qresult = false })
	)

	/**
	 * @brief Key for QueryVariantType.
	 */
	struct KeyFor_QueryVariantType final {
		std::vector<ValueType<>> underlying_types;

		[[nodiscard]]
		auto operator<=>(const KeyFor_QueryVariantType&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			// Note that a variant's component types are *not* ordered, so we have to order them.
			// Let's just hash the components, order them, and then hash the ordered list of hashes.
			std::vector<base::Bit256> hashes{};
			hashes.reserve(underlying_types.size());
			for (const auto& underlying_type: underlying_types)
				hashes.push_back(underlying_type.queryUnstablePerfectHash());
			std::ranges::sort(hashes, [](const auto& a, const auto& b) { return a < b; });

			hashing::SHA256 hasher{};
			for (const auto& hash: hashes) addToHash(hasher, hash);
			return hasher.finalize();
		}
	};

	/**
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryVariantType, KeyFor_QueryVariantType, VariantAbstractType, ({ .uses_qresult = false })
	)

	/**
	 * @brief Key for QueryOptionalType.
	 */
	struct KeyFor_QueryOptionalType final {
		/// The type `T` held by the optional `?T`.
		ValueType<> value_type;

		[[nodiscard]]
		auto operator<=>(const KeyFor_QueryOptionalType&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			return hashing::justHash<hashing::SHA256>(value_type);
		}
	};

	/**
	 * @brief The optional type `?T`.
	 *
	 * It really just creates a special variant type of `T` and `None`, marked as representing
	 * an optional. Unlike a plain variant its alternatives are not reordered: `T` is always the
	 * first one and `None` the second one. It is printed as `?T`, exposes the optional interface,
	 * and is a distinct type from the plain variant `T | None` created by QueryVariantType.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryOptionalType, KeyFor_QueryOptionalType, VariantAbstractType, ({ .uses_qresult = false })
	)

	/**
	 * @brief Key for QueryFunctionType.
	 */
	struct KeyFor_QueryFunctionType final {
		/**
		 * @brief The types of the parameters of the function.
		 */
		std::vector<ValueType<>> parameter_types;

		/**
		 * @brief The result type of the function.
		 */
		ValueType<> result_type;

		/**
		 * @brief Whether the function type is pure or not.
		 *
		 * See documentation of FunctionAbstractType for details.
		 */
		bool pure = false;

		/**
		 * @brief Whether the function type is a raw function or a closure.
		 *
		 * See documentation of FunctionAbstractType for details.
		 */
		FunctionKind kind = FunctionKind::Raw;

		[[nodiscard]]
		auto operator<=>(const KeyFor_QueryFunctionType&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			hashing::SHA256 hasher{};
			for (const auto& param_type: parameter_types) addToHash(hasher, param_type);
			addToHash(hasher, result_type);
			addToHash(hasher, pure);
			addToHash(hasher, kind);
			return hasher.finalize();
		}
	};

	/**
	 * @brief Query to get the Function type.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryFunctionType,
		KeyFor_QueryFunctionType,
		FunctionAbstractType,
		({ .uses_qresult = false })
	)

	/**
	 * @brief Get the `typeoperator` type, the compile-time only function type `(type) -> type`
	 * of FunctionKind::TypeOperator.
	 */
	FunctionAbstractType getTypeOperatorType(query::Context& ctx);

	/**
	 * @brief Query to get the Class type.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryClassType, compiler::helios::SymID, ClassAbstractType, ({ .uses_qresult = false })
	)

	/**
	 * @brief Key for QueryTypeTemplateType.
	 */
	struct KeyFor_QueryTypeTemplateType final {
		TypeTemplateAbstractType::Source source;

		[[nodiscard]]
		auto operator<=>(const KeyFor_QueryTypeTemplateType&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			hashing::SHA256 hasher{};
			addToHash(hasher, source);
			return hasher.finalize();
		}
	};


	/**
	 * @brief Query to get the TypeTemplate.
	 *
	 * @TODO: #3177 revisit this query
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryTypeTemplateType,
		KeyFor_QueryTypeTemplateType,
		TypeTemplateAbstractType,
		({ .uses_qresult = false })
	)

	/**
	 * @brief Key for QueryTemplateDeductionPlaceholderType.
	 */
	struct KeyFor_QueryTemplateDeductionPlaceholderType final {
		/**
		 * @brief The template whose type parameter is replaced by the placeholder.
		 */
		helios::SymID template_symbol;

		/**
		 * @brief The index of the replaced template parameter.
		 */
		usize parameter_index;

		/**
		 * @brief The kind of the replaced template parameter, with the operand of a
		 * `typeoperator` parameter.
		 */
		TemplateDeductionPlaceholderAbstractType::PlaceholderKind placeholder_kind
		    = TemplateDeductionPlaceholderAbstractType::TemplateType{};

		[[nodiscard]]
		auto operator<=>(const KeyFor_QueryTemplateDeductionPlaceholderType&) const = default;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			hashing::SHA256 hasher{};
			addToHash(hasher, template_symbol);
			addToHash(hasher, parameter_index);
			addToHash(hasher, placeholder_kind.index());
			if (const auto* ref_kind
			    = std::get_if<TemplateDeductionPlaceholderAbstractType::RefKind>(&placeholder_kind))
				addToHash(hasher, ref_kind->operand);
			return hasher.finalize();
		}
	};

	/**
	 * @brief Query to get the placeholder of a template type parameter used in template argument
	 * deduction.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryTemplateDeductionPlaceholderType,
		KeyFor_QueryTemplateDeductionPlaceholderType,
		TemplateDeductionPlaceholderAbstractType,
		({ .uses_qresult = false })
	)
}
