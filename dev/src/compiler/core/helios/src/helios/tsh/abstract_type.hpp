// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file abstract_type.hpp
 * @brief Interface of the AbstractType class.
 *
 * The interface is not aware of the private implementation hierarchy (AbstractTypeImpl)
 * in any way other than its existence and name.
 */

#pragma once

#include "kind.hpp"
#include "type_properties.hpp"

#include <base/collections/optional.hpp>
#include <base/pointers/ref.hpp>
#include <base/types/ints.hpp>

#include <hashing/add_to_hash.hpp>
#include <query_framework/context/context_fd.hpp>
#include <query_framework/query_result.hpp>

#include <concepts>
#include <string>

/**
 * @brief Several type definitions for quick reference,
 * like Impl=SomeAbstractType##Impl and Pimpl=Impl*.
 * @param SomeAbstractType The class name from the `AbstractType` hierarchy.
 */
#define SETUP_TYPE(SomeAbstractType)       \
	using Impl   = SomeAbstractType##Impl; \
	using Pimpl  = Ref<Impl>;              \
	using CPimpl = CRef<Impl>;

/**
 * @brief Several type definitions for quick reference,
 * like Impl=SomeAbstractType##Impl and Pimpl=Impl*, and the KIND constant.
 * @param SomeAbstractType The class name from the AbstractType hierarchy.
 * @param BaseAbstractType The base class of SomeAbstractType. Since AbstractType itself does not
 * have a base class, this macro should not be used in the definition of AbstractType.
 * @param TypeKind The Kind of the types described by SomeAbstractType.
 */
#define SETUP_TYPE_WITH_BASE(SomeAbstractType, BaseAbstractType, TypeKind) \
	SETUP_TYPE(SomeAbstractType)                                           \
	using BImpl                = BaseAbstractType##Impl;                   \
	using Base                 = BaseAbstractType;                         \
	using BPimpl               = Ref<BImpl>;                               \
	using CBPimpl              = CRef<BImpl>;                              \
	static constexpr Kind KIND = Kind::TypeKind;

/**
 * @brief Constructor from SomeAbstractType##Impl*.
 *
 * @param SomeAbstractType The class name from the AbstractType hierarchy.
 */
#define CONSTRUCT_FROM_IMPLEMENTATION(SomeAbstractType)   \
	explicit(false) SomeAbstractType(const CPimpl pimpl): \
		  Base(CBPimpl(reinterpret_cast<const BImpl*>(pimpl.get()))) {}

/**
 * @brief Template constructor from the AbstractTypeImpl* hierarchy with a dynamic cast check.
 * @param SomeAbstractType The class name from the AbstractType hierarchy.
 */
#define CONSTRUCT_WITH_CHECKED_CAST(SomeAbstractType)             \
	template<std::derived_from<AbstractType> ABSTRACT_TYPE>       \
	explicit(false) SomeAbstractType(const ABSTRACT_TYPE& other): \
		  Base((const CBPimpl) other.getPimpl()) {                \
		checkKindCast(other.getKind(), KIND);                     \
	}

namespace compiler::tsh {

	class AbstractTypeImpl;
	class AbstractType;
	class TypeInterface;

	/**
	 * @brief Panic if a type of the @p actual kind is cast to a type of the @p expected kind.
	 */
	void checkKindCast(Kind actual, Kind expected);

	/**
	 * @brief The AbstractType class and its subclasses form a lightweight type interface hierarchy.
	 *
	 * An object from the AbstractType hierarchy, like IntegralInfo, FunctionInfo etc. hold a
	 * pointer to an implementation object (pImpl) from the AbstractTypeImpl hierarchy.
	 *
	 * The AbstractType hierarchy is meant to be maximally lightweight. A type represented by a
	 * AbstractType object is uniquely identified by its underlying pImpl. This means that types
	 * represented by AbstractType objects are efficient to compare against each other. However,
	 * method calls are forwarded to the pImpl, which makes them cost extra in terms of jumps.
	 *
	 * Note, that the AbstractType hierarchy is visible to the rest of the compiler, while the
	 * AbstractTypeImpl hierarchy is only visible in the .cpp file of the typesystem
	 * module.
	 */
	class AbstractType {
	public:
		SETUP_TYPE(AbstractType)

		/**
		 * @brief Get the Kind of the type described by this object.
		 * @return The Kind of the type described by this object.
		 */
		[[nodiscard]]
		Kind getKind() const;

		/**
		 * @brief Get the TypeInterface of the type described by this object.
		 * @param ctx The Query Context necessary to deduce interfaces.
		 * @return The TypeInterface of the type described by this object.
		 */
		[[nodiscard]]
		CRef<TypeInterface> getInterface(query::Context& ctx) const;

		/**
		 * @brief Same as @ref getInterface, but returns the failure of the interface creation
		 * instead of throwing it.
		 * @param ctx The Query Context necessary to deduce interfaces.
		 * @return The TypeInterface of the type described by this object, or a failure.
		 */
		[[nodiscard]]
		CRef<query::QResult<TypeInterface>> getInterfaceResult(query::Context& ctx) const;

		/**
		 * @brief Check if the type is a simple type, which correlates heavily with the type being
		 * more efficient to be passed by copy instead of by reference.
		 * @return Whether the type is a simple type.
		 */
		[[nodiscard]]
		bool isSimple() const;

		/**
		 * @brief The properties of the type, such as whether it is copyable.
		 * @note Uses `QueryTypeProperties`, and throws its failure.
		 */
		[[nodiscard]]
		const TypeProperties& getProperties(query::Context& ctx) const;

		/**
		 * @brief Determines weather the type has a trivial destructor.
		 * For more information look in `value_type.hpp`
		 *
		 * @return true if the type has a trivial destructor, false otherwise.
		 */
		[[nodiscard]]
		bool isTriviallyDestructible(query::Context& ctx) const;

		/**
		 * @brief Determines weather the type has a default constructor.
		 * For more information look in `value_type.hpp`
		 *
		 * @return true if the type has a default constructor, false otherwise.
		 */
		bool isDefaultConstructible(query::Context& ctx) const;

		/**
		 * @brief Determines weather the type has a trivial zero constructor.
		 * For more details look in `value_type.hpp`.
		 * @return true if the type can be default initialized by zeros, false otherwise
		 */
		bool isTriviallyZeroInitializable(query::Context& ctx) const;

		/**
		 * @brief Checks if a value of this type can be copied.
		 * For more information look in `value_type.hpp`
		 *
		 * @return True if the type is copyable, false otherwise.
		 */
		bool isCopyable(query::Context& ctx) const;

		/**
		 * @brief Checks if a value of this type can be copied trivially by just copying the values
		 * bytes. This is not true for types like Lists, Strings or aggregate types storing them.
		 * For more information look in `value_type.hpp`
		 *
		 * @return True if the symbol is trivially copyable, false otherwise.
		 */
		bool isTriviallyCopyable(query::Context& ctx) const;

		/**
		 * @brief Which comparison operators the values of this type support, either declared by
		 * the user or generated. See `TypeProperties::supported_comparisons`.
		 */
		[[nodiscard]]
		const ComparisonSupport& getSupportedComparisons(query::Context& ctx) const;

		/**
		 * @brief Whether a value of this type can be turned into text with `toString`. See
		 * `TypeProperties::is_stringifiable`.
		 */
		[[nodiscard]]
		bool isStringifiable(query::Context& ctx) const;

		/**
		 * @brief Whether a value of this type can be hashed with `toHash`. See
		 * `TypeProperties::is_hashable`.
		 */
		[[nodiscard]]
		bool isHashable(query::Context& ctx) const;

		/**
		 * @brief Check if the type is a numeric type.
		 * @return Whether the type is numeric.
		 */
		[[nodiscard]]
		bool isNumeric() const {
			return getKind() == tsh::Kind::Integral or getKind() == tsh::Kind::Float;
		}

		/**
		 * @brief The default constructor is deleted.
		 * This class must be instantiated only from meaningful pieces of data.
		 * See the other constructors.
		 */
		AbstractType() = delete;

		/**
		 * @brief Construct by upcasting.
		 *
		 * It is possible to cast up and down the AbstractType hierarchy. This means that
		 * an IntegralInfo object can be cast to a AbstractType object. After all, a description
		 * of an integral type is a description of just "a type".
		 *
		 * @tparam ABSTRACT_TYPE The type of the argument from the AbstractType hierarchy.
		 * @param other The object to be upcast from.
		 *
		 */
		template<std::derived_from<AbstractType> ABSTRACT_TYPE>
		explicit AbstractType(const ABSTRACT_TYPE& other): pimpl(other.pimpl) {}

		/**
		 * @brief Cast the object to another type from the AbstractType hierarchy in an OOP way.
		 * @note OOP-style method provided for convenience. It is equivalent to a manual conversion.
		 * @tparam ABSTRACT_TYPE The target type from the AbstractType hierarchy.
		 */
		template<std::derived_from<AbstractType> ABSTRACT_TYPE>
		ABSTRACT_TYPE as() const {
			return ABSTRACT_TYPE(*this);
		}

		/**
		 * @brief This type as @p ABSTRACT_TYPE, or empty if it is another kind of type. Unlike
		 * as(), it does not panic on another kind of type.
		 */
		template<std::derived_from<AbstractType> ABSTRACT_TYPE>
		[[nodiscard]]
		base::Optional<ABSTRACT_TYPE> tryAs() const {
			if (getKind() != ABSTRACT_TYPE::KIND) return {};
			return as<ABSTRACT_TYPE>();
		}

		/**
		 * @brief Compare with another AbstractType.
		 *
		 * The comparison is arbitrary and should only be used for
		 * indexing ordered data structures or comparing for equality.
		 *
		 * @param other The other AbstractType.
		 * @return The result of comparison, dependent on the value of the pImpl pointer.
		 */
		[[nodiscard]]
		auto operator<=>(const AbstractType& other) const = default;

		/**
		 * @brief Get pointer to the underlying AbstractTypeImpl object.
		 * @return Pointer to the underlying AbstractTypeImpl object.
		 */
		[[nodiscard]]
		CRef<AbstractTypeImpl> getPimpl() const {
			return pimpl;
		}

		/**
		 * @brief Whether the type carries any information, in an information-theoretic sense. For
		 * example, the unit and void types does not carry any information, while other types do.
		 * @param ctx Query context needed to process complex types, esp. classes.
		 * @return Whether the type carries information.
		 */
		[[nodiscard]]
		bool carriesInformation(query::Context& ctx) const;

		/**
		 * @brief Get the text representation of this type.
		 * @return The text representation of this type.
		 */
		[[nodiscard]]
		const std::string& toString() const;

		/**
		 * @brief Returns a source-oriented representation of this abstract type.
		 *
		 * Unlike @ref toString, whose output may contain internal type-system terminology, the
		 * returned representation follows canonical Duckling source syntax whenever the type has a
		 * type-expression spelling, for example `funptr(i64) -> bool | i64` or `(i64) -> bool`.
		 * Compiler-level types which cannot currently be written as type expressions use a
		 * human-readable representation instead, for example `Type template: Boxed`. Class and
		 * template names include enclosing namespaces and
		 * classes, but omit module paths and import aliases. Names therefore need not be unique
		 * across modules or directly resolvable from the caller's scope.
		 *
		 * @param ctx Query context used to resolve namespace-qualified class names and baked
		 * template arguments.
		 * @return A string containing the source-oriented representation of this type.
		 */
		[[nodiscard]]
		std::string sourceTypeName(query::Context& ctx) const;

		[[nodiscard]]
		u64 queryUnstablePerfectHash() const;

		friend constexpr void addToHash(
			hashing::hash_algorithm auto& h, const AbstractType& t
		) noexcept {
			addToHash(h, t.queryUnstablePerfectHash());
		}

	protected:
		/**
		 * @brief Construct from an object from the AbstractTypeImpl hierarchy.
		 * @param pimpl A pointer to a type implementation object.
		 */
		AbstractType(const CRef<AbstractTypeImpl> pimpl): pimpl(pimpl) {}

		friend class AbstractTypeImpl;

		/**
		 * @brief The pointer to the (probably significantly heavier) object carrying
		 * the implementation which describes the types represented by this object.
		 */
		CRef<AbstractTypeImpl> pimpl;
	};
}
