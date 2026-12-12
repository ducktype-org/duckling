// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file types.hpp
 * @brief Interfaces of the simpler kinds of types.
 *
 * The interfaces are not aware of the private implementation hierarchy in any way other than its
 * existence and name.
 */

#pragma once
#include "abstract_type.hpp"
#include "function_kind.hpp"
#include "value_type.hpp"

#include <helios/symbols/symbol_abi.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <base/collections/optional.hpp>
#include <base/types/bits_and_bytes.hpp>

#include <variant>

namespace compiler::tsh {
	class UnitAbstractTypeImpl;
	class VoidAbstractTypeImpl;
	class ByteAbstractTypeImpl;
	class BoolAbstractTypeImpl;
	class CharAbstractTypeImpl;
	class IntegralAbstractTypeImpl;
	class FloatAbstractTypeImpl;
	class RawPointerAbstractTypeImpl;
	class PointerAbstractTypeImpl;
	class ManyPointerAbstractTypeImpl;
	class CPointerAbstractTypeImpl;
	class SliceAbstractTypeImpl;
	class TupleAbstractTypeImpl;
	class FunctionAbstractTypeImpl;
	class StaticArrayAbstractTypeImpl;
	class VariantAbstractTypeImpl;
	class ClassAbstractTypeImpl;
	class NamespaceAbstractTypeImpl;
	class ModuleAbstractTypeImpl;
	class MetaAbstractTypeImpl;
	class ImportAbstractTypeImpl;
	class TypeTemplateAbstractTypeImpl;
	class TemplateDeductionPlaceholderAbstractTypeImpl;

	/******************\
	|    BASIC TYPES   |
	\******************/

	/**
	 * @brief The Unit type.
	 *
	 * The Unit type is the type with only one value -- the empty tuple ().
	 */
	class UnitAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(UnitAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Unit;

		CONSTRUCT_WITH_CHECKED_CAST(UnitAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(UnitAbstractType)
	};

	/**
	 * @brief The Void type.
	 *
	 * The Void type has no values. It is uninstantiable.
	 * This can be used to mark functions which must never return.
	 *
	 * The Void type is a subtype of every type.
	 * While this may seem strange, it is useful in generic variance contexts.
	 */
	class VoidAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(VoidAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Void;

		CONSTRUCT_WITH_CHECKED_CAST(VoidAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(VoidAbstractType)
	};

	/**
	 * @brief The Byte type.
	 *
	 * A value of the Byte type holds exactly one byte.
	 * It may be desirable to use a type which represents exactly a byte
	 * instead of an Integral of size 8 or a Char when it is particularly
	 * important that the underlying data is a byte, e.g. in cryptography.
	 */
	class ByteAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(ByteAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Byte;

		CONSTRUCT_WITH_CHECKED_CAST(ByteAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(ByteAbstractType)
	};

	/**
	 * @brief The Bool type.
	 *
	 * Despite having a size of 8 bits, a value of the Bool type can be
	 * only one of two values: true (1) and false (0).
	 */
	class BoolAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(BoolAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Bool;

		CONSTRUCT_WITH_CHECKED_CAST(BoolAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(BoolAbstractType)
	};

	/**
	 * @brief The Char type.
	 *
	 * A value of this type represents a character.
	 * It is not decided how encodings other than ASCII will be supported yet.
	 */
	class CharAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(CharAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Char;

		CONSTRUCT_WITH_CHECKED_CAST(CharAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(CharAbstractType)
	};

	/**
	 * @brief The Integral types.
	 *
	 * Each Integral type has a size which is a power of two between 8 and 128 (inclusive).
	 * Additionally, it can be signed or unsigned.
	 */
	class IntegralAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(IntegralAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Integral;

		enum class Signedness : bool { Signed = true, Unsigned = false };

		/**
		 * @brief Get the size of the integral type.
		 * @return The size of the type.
		 */
		[[nodiscard]]
		Bits getSize() const;

		/**
		 * @return true if the integer is singed
		 */
		[[nodiscard]]
		Signedness getSignedness() const;

		CONSTRUCT_WITH_CHECKED_CAST(IntegralAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(IntegralAbstractType)
	};

	/**
	 * @brief The Float types.
	 *
	 * The Float types come in sizes being powers of two between 16 and 128 (inclusive),
	 * as well as 80 bits.
	 */
	class FloatAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(FloatAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Float;

		/**
		 * @brief Get the size of the floating point type.
		 * @return The size of the type.
		 */
		[[nodiscard]]
		Bits getSize() const;

		CONSTRUCT_WITH_CHECKED_CAST(FloatAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(FloatAbstractType)
	};

	/*******************\
	|   POINTER TYPES   |
	\*******************/

	/**
	 * @brief The Raw Pointer type.
	 *
	 * A value of this type is simply a memory address.
	 */
	class RawPointerAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(RawPointerAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::RawPointer;

		[[nodiscard]]
		bool isMutable() const;

		CONSTRUCT_WITH_CHECKED_CAST(RawPointerAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(RawPointerAbstractType)
	};

	/**
	 * @brief The (typed) pointer to single types.
	 *
	 * A value of this type is simply a memory address.
	 * However, it is statically known what the type of the pointee is.
	 */
	class PointerAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(PointerAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Pointer;

		/**
		 * @brief Gets the underlying ValueType of the Pointer type.
		 * @return The underlying ValueType of the Pointer type.
		 */
		[[nodiscard]]
		ValueType<> getPointee() const;

		/**
		 * @brief Gets the underlying type of the Pointer type.
		 * @return The underlying type.
		 */
		[[nodiscard]]
		AbstractType getUnderlyingType() const;

		CONSTRUCT_WITH_CHECKED_CAST(PointerAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(PointerAbstractType)
	};

	/**
	 * @brief The pointer to many types.
	 * It has different layout in the DBC backend than basic pointer.
	 *
	 * A value of this type is simply a memory address.
	 * However, it is statically known what the type of the pointee is.
	 */
	class ManyPointerAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(ManyPointerAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::ManyPointer;
		/**
		 * @brief A pointer to many values of the same type.
		 * It has different layout in the DVM than a basic pointer.
		 *
		 * A value of this type is simply a memory address.
		 * It is statically known what the type of the pointee is.
		 */
		[[nodiscard]]
		ValueType<> getPointee() const;

		/**
		 * @brief Gets the underlying type of the Pointer type.
		 * @return The underlying type.
		 */
		[[nodiscard]]
		AbstractType getUnderlyingType() const;

		CONSTRUCT_WITH_CHECKED_CAST(ManyPointerAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(ManyPointerAbstractType)
	};

	/**
	 * @brief The C pointer type.
	 * It has different layout in the DBC backend than basic pointer.
	 *
	 * A value of this type is simply a memory address.
	 * However, it is statically known what the type of the pointee is.
	 */
	class CPointerAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(CPointerAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::CPointer;

		/**
		 * It has different layout in the DVM than basic pointer.
		 *
		 * A value of this type is simply a memory address.
		 * It is statically known what the type of the pointee is.*/
		[[nodiscard]] ValueType<> getPointee() const;

		/**
		 * @brief Gets the underlying type of the Pointer type.
		 * @return The underlying type.
		 */
		[[nodiscard]]
		AbstractType getUnderlyingType() const;

		CONSTRUCT_WITH_CHECKED_CAST(CPointerAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(CPointerAbstractType)
	};

	/**
	 * @brief The Slice type.
	 */
	class SliceAbstractType final: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(SliceAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Slice;

		[[nodiscard]] ValueType<> getElementType() const;

		CONSTRUCT_WITH_CHECKED_CAST(SliceAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(SliceAbstractType)
	};

	/*******************\
	|  COMPOSITE TYPES  |
	\*******************/

	/**
	 * @brief The Tuple types.
	 *
	 * Each Tuple type is simply a tuple of elements, with additional specification
	 * about whether these elements are mutable or not.
	 *
	 * For example, (A, B) and (A, mut B) are two different tuple types.
	 * Nota bene, the former is implicitly coercible to the latter.
	 */
	class TupleAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(TupleAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Tuple;

		[[nodiscard]]
		const std::vector<ValueType<>>& getComponents() const;

		[[nodiscard]]
		std::vector<AbstractType> getComponentAbstractTypes() const;

		/**
		 * @brief Whether every component is a direct `type`, `()` or a tuple which `isTupleOfTypes`.
		 */
		[[nodiscard]]
		bool isTupleOfTypes() const;

		CONSTRUCT_WITH_CHECKED_CAST(TupleAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(TupleAbstractType)
	};

	/**
	 * @brief The Function types.
	 *
	 * Each function type has a list of parameter types and a return type.
	 * Additionally, it may be a pure function and it has a FunctionKind.
	 *
	 * While function parameter types and return types are rather self explanatory,
	 * purity and the kind are not.
	 *
	 * A function is **pure** if it has no side effects. That means, that calling it
	 * multiple times with the same arguments will always yield the same result
	 * and the same global state of the program.
	 *
	 * Marking a function pure is useful
	 * for functional programming, but is not much more than a way for the user
	 * to protect themselves from themselves. The compiler can assist the user by
	 * checking if the user's purity expectations are satisfied.
	 *
	 * By default, a function is not pure, because Duckling is a predominantly imperative
	 * language and use of global values and shared states is expected. Also, it's
	 * easier to introduce a `pure` annotation than a `nonpure` annotation.
	 *
	 * A **raw** function (`funptr(A) -> R`) is not associated with any object. It is, in
	 * effect, a C-like function pointer: the address of the code of the function.
	 *
	 * A **closure** (`(A) -> R`) can be thought of as a function object, like a lambda
	 * with captures or a partially applied function. It carries, besides the code, an
	 * environment with captures and bindings. A closure cannot be converted to a raw
	 * function, but a raw function can be converted to a closure with an empty environment.
	 *
	 * A closure can be pure if it does not change its captures.
	 */
	class FunctionAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(FunctionAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Function;

		/**
		 * @brief Gets the parameter types of the function type.
		 * @return The parameter types of the function type.
		 */
		[[nodiscard]]
		const std::vector<ValueType<>>& getParameterTypes() const;

		/**
		 * @brief Gets the result type of the function type.
		 * @return The result type of the function type.
		 */
		[[nodiscard]]
		ValueType<> getResultType() const;

		/**
		 * @brief Check whether the function type is pure or not.
		 * @return Whether the function type is pure or not.
		 */
		[[nodiscard]]
		bool isPure() const;

		/**
		 * @brief Gets whether the function type is a raw function or a closure.
		 */
		[[nodiscard]]
		FunctionKind getFunctionKind() const;

		CONSTRUCT_WITH_CHECKED_CAST(FunctionAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(FunctionAbstractType)
	};

	class StaticArrayAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(StaticArrayAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::StaticArray;

		/**
		 * @brief Gets the type of the elements of the dynamic array.
		 * @return The type of the elements of the dynamic array.
		 */
		[[nodiscard]]
		ValueType<> getElementType() const;

		/**
		 * @brief Gets the element count of the static array.
		 * @return The number of elements in the static array.
		 */
		[[nodiscard]]
		usize getSize() const;

		CONSTRUCT_WITH_CHECKED_CAST(StaticArrayAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(StaticArrayAbstractType)
	};

	/**
	 * @brief The Variant types.
	 *
	 * The value of a variant type is (conceptually) equal to a value of
	 * exactly one of its component types. In practice, we mark the type of the
	 * dynamic value using additional discriminatory bytes, or more cleverly if possible.
	 */
	class VariantAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(VariantAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Variant;

		[[nodiscard]]
		const std::vector<ValueType<>>& getUnderlyingTypes() const;

		[[nodiscard]]
		ValueType<> getMember(usize index) const;

		/**
		 * @brief Whether this variant is the optional `?T`, i.e. `T | None` printed and exposing
		 * its interface as an optional.
		 */
		[[nodiscard]]
		bool representsOptionalType() const;

		/**
		 * @brief The type `T` held by the optional `?T`. It is always the first alternative, and
		 * `None` the second one.
		 * @pre representsOptionalType()
		 */
		[[nodiscard]]
		ValueType<> getOptionalValueType() const;

		CONSTRUCT_WITH_CHECKED_CAST(VariantAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(VariantAbstractType)
	};

	/**
	 * @brief The Class types.
	 *
	 * This kind of types is by far the most complex in implementation.
	 *
	 * A Class type may be cyclically dependent on itself, which is why construction
	 * requires only a Symbol ID (which then leads to the place of definition in the PST,
	 * whence all required AbstractTypermation is gathered).
	 *
	 * A Class may have zero or one base classes and may implement arbitrarily many interfaces.
	 * A Class may define its own member fields and member functions. All of the above can be
	 * accessed via ClassAbstractType methods.
	 */
	class ClassAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(ClassAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Class;

		/**
		 * Gets the SymID of the class type.
		 * @return The SymID of the class type.
		 */
		[[nodiscard]]
		compiler::helios::SymID getSymbol() const;

		/**
		 * @brief Returns the ABI of this class, derived from its `extern` specifiers.
		 *
		 * Returns `DefaultAbi` for plain classes and `CAbi` for classes annotated
		 * with `extern("C")`.
		 */
		[[nodiscard]]
		compiler::helios::SymbolABI getABI(query::Context& ctx) const;

		/**
		 * Gets the type of the base class.
		 * @param ctx The Query Context necessary to refer to the definition of the class.
		 * @return The type of the base class.
		 */
		[[nodiscard]]
		base::Optional<ClassAbstractType> getBaseClassType(query::Context& ctx) const;

		/**
		 * Gets the symbol of the base class.
		 * @param ctx The Query Context necessary to refer to the definition of the class.
		 * @return The symbol of the base class.
		 */
		[[nodiscard]]
		base::Optional<compiler::helios::SymID> getBaseClassSymbol(query::Context& ctx) const;

		/**
		 * Gets the symbols of implemented interfaces.
		 * @param ctx The Query Context necessary to refer to the definition of the class.
		 * @return The symbols of implemented interfaces.
		 */
		[[nodiscard]]
		std::vector<ClassAbstractType> getImplementedInterfaceTypes(query::Context& ctx) const;
		// @TODO: change return type to InterfaceAbstractType when interface type is created.

		[[nodiscard]]
		std::vector<compiler::helios::SymID> getImplementedInterfaceSymbols(query::Context& ctx
		) const;

		CONSTRUCT_WITH_CHECKED_CAST(ClassAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(ClassAbstractType)
	};

	/***********************\
	|  MISCELLANEOUS TYPES  |
	\***********************/

	class NamespaceAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(NamespaceAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Namespace;

		CONSTRUCT_WITH_CHECKED_CAST(NamespaceAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(NamespaceAbstractType)
	};

	class ModuleAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(ModuleAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Module;

		CONSTRUCT_WITH_CHECKED_CAST(ModuleAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(ModuleAbstractType)
	};

	// The Meta type is the type which hold values being types.
	// One could write, for example, `type myInt64 = i64;`.
	// Might be useful for generic interfaces and compile time code execution.
	class MetaAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(MetaAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Meta;

		CONSTRUCT_WITH_CHECKED_CAST(MetaAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(MetaAbstractType)
	};

	class ImportAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(ImportAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::Import;

		CONSTRUCT_WITH_CHECKED_CAST(ImportAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(ImportAbstractType)
	};

	/**
	 * @brief The Type Template type.
	 *
	 * A Type Template represents an "incomplete" type.
	 *
	 * This is a compile-time concept used primarily to implement generics.
	 * A type template cannot hold values or exist in the final program's memory on its own,
	 * baking it with template arguments (e.g., `List[i64]`) results in a concrete type.
	 *
	 * @TODO: #717 This may come in handy when implementing generics/templates. This implementation
	 * may change then.
	 */
	class TypeTemplateAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(TypeTemplateAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::TypeTemplate;

		/**
		 * @brief The origin of the template/generic -- the user-defined generic symbol.
		 */
		using Source = helios::SymID;

		/**
		 * @brief Gets the source of this template.
		 * @return The template source.
		 */
		[[nodiscard]] Source getSource() const;

		CONSTRUCT_WITH_CHECKED_CAST(TypeTemplateAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(TypeTemplateAbstractType)
	};

	/**
	 * @brief The type substituted for a type parameter of a template while its arguments are
	 * deduced. This type serves two different purpose, first be used where the `T` template
	 * parameter and second one to replace the type where the `refkind <inner type>` is used.
	 *
	 * For example:
	 * ```
	 * template(T: type, refkind: typeoperator)
	 * fun foo(a: T | str, b: refkind i64) = {...}
	 * ```
	 * First function param create a variant of `str` and this type and the second parameter
	 * returns this type with the `i64` kept inside in `getOperand()`.
	 */
	class TemplateDeductionPlaceholderAbstractType: public AbstractType {
	public:
		SETUP_TYPE_WITH_BASE(TemplateDeductionPlaceholderAbstractType, AbstractType)

		static constexpr Kind KIND = Kind::TemplateDeductionPlaceholder;

		/**
		 * @brief The template whose parameter this placeholder stands for.
		 */
		[[nodiscard]] helios::SymID getTemplate() const;

		/**
		 * @brief The index of the template parameter this placeholder stands for.
		 */
		[[nodiscard]] usize getParameterIndex() const;

		/**
		 * @brief The placeholder of a `type` parameter, like `T`.
		 */
		struct TemplateType final {
			[[nodiscard]]
			auto operator<=>(const TemplateType&) const
				= default;
		};

		/**
		 * @brief The placeholder of a `typeoperator` parameter applied to an operand, like
		 * `refkind` in `refkind T`.
		 */
		struct RefKind final {
			/**
			 * @brief The type the operator is applied to, like `T` in `refkind T`.
			 */
			ValueType<> operand;

			[[nodiscard]]
			auto operator<=>(const RefKind&) const
				= default;
		};

		/**
		 * @brief The kind of the template parameter a placeholder stands for.
		 */
		using PlaceholderKind = std::variant<TemplateType, RefKind>;

		/**
		 * @brief The kind of the template parameter this placeholder stands for.
		 */
		[[nodiscard]] const PlaceholderKind& getPlaceholderKind() const;

		CONSTRUCT_WITH_CHECKED_CAST(TemplateDeductionPlaceholderAbstractType)

		CONSTRUCT_FROM_IMPLEMENTATION(TemplateDeductionPlaceholderAbstractType)
	};
}
