// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/abstract_type.hpp>
#include <helios/tsh/kind.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/types.hpp>
#include <helios/tsh/view_access.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/pointers/box.hpp>

#include <query_framework/context/context_fd.hpp>

#include <utility>
#include <vector>

namespace compiler::helios {
	// Forwards:
	struct ClassSymbolData;
}

namespace compiler::tsh {
	/**
	 * @brief The AbstractTypeImpl class and its subclasses are a heavy type implementation
	 * hierarchy.
	 *
	 * An object from the AbstractTypeImpl hierarchy, like IntegralAbstractTypeImpl,
	 * FunctionAbstractTypeImpl etc. hold all the data describing a type (hence, they are heavy).
	 * This data includes:
	 * - the Kind of the type,
	 * - the size of a value of the type,
	 * - the TypeInterface of the type (fields and methods associated with the type), and
	 * - other kind-specific information, like
	 *   - signedness (for integral types), and
	 *   - member types (for tuples, functions, variants, and similar "composite" types).
	 *
	 * All methods of a AbstractTypeImpl subclass which should be accessible to the rest of the
	 * compiler must be forwarded in the corresponding AbstractType subclass.
	 *
	 * The AbstractTypeImpl hierarchy should not be included in any header files. It is the
	 * private representation used by the Type System and should only be used in source code files
	 * of the Type System.
	 */
	class AbstractTypeImpl {
	public:
		/**
		 * @brief Gets the Kind of the type described by this object.
		 * @return The Kind of the type described by this object.
		 */
		[[nodiscard]]
		virtual Kind getKind() const = 0;

		/**
		 * Get the complete interface of the type (including default methods and user-defined ones).
		 * @note Uses an internal query for caching.
		 */
		[[nodiscard]]
		CRef<TypeInterface> getInterface(query::Context& ctx) const;

		/**
		 * Same as @ref getInterface, but gives the caller the failure instead of throwing it, for
		 * the queries that cannot let a query-failure exception escape their `provide`.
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
		 * @brief Determines weather the type has a trivial destructor.
		 * For more details look in `value_type.hpp`.
		 *
		 * @return true if the type has a trivial destructor, false otherwise.
		 */
		[[nodiscard]]
		virtual bool isTriviallyDestructible(query::Context& ctx) const = 0;

		/**
		 * @brief Determines weather the type has a default constructor.
		 * For more details look in `value_type.hpp`.
		 *
		 * @return true if the type has a default constructor, false otherwise.
		 */
		[[nodiscard]]
		virtual bool isDefaultConstructible(query::Context& ctx) const = 0;

		/**
		 * @brief Determines weather the type has a trivial zero constructor.
		 * For more details look in `value_type.hpp`.
		 *
		 * @return true if the type can be default initialized by zeros, false otherwise
		 */
		[[nodiscard]]
		virtual bool isTriviallyZeroInitializable(query::Context& ctx) const = 0;

		/**
		 * @brief Checks if a value of this type can be copied.
		 * For more details look in `value_type.hpp`.
		 *
		 * @return True if the type is copyable, false otherwise.
		 */
		[[nodiscard]]
		virtual bool isCopyable(query::Context& ctx) const = 0;

		/**
		 * @brief Checks if a value of this type can be copied trivially by just copying the values
		 * bytes.
		 * For more details look in `value_type.hpp`.
		 *
		 * @return True if the symbol is trivially copyable, false otherwise.
		 */
		[[nodiscard]]
		virtual bool isTriviallyCopyable(query::Context& ctx) const = 0;

		/**
		 * @brief Checks if a copy of a value of this type would carry a `ref mut` out of it.
		 * For more details look in `value_type.hpp`.
		 *
		 * @return True if a copy carries a `ref mut`, false otherwise.
		 */
		[[nodiscard]]
		virtual bool copyCarriesRefSliceMut(query::Context&) const {
			return false;
		}

		/**
		 * @brief Get the text representation of this type.
		 * @return The text representation of this type.
		 */
		[[nodiscard]]
		const std::string& toString() const {
			// @TODO: this is just a draft, in the future this method may
			// have verbosity / depth given as parameter
			return representation;
		}

		/**
		 * @brief Whether the type carries any information, in an information-theoretic sense. For
		 * example, the unit and void types does not carry any information, while other types do.
		 * @param ctx Query context needed to process complex types, esp. classes.
		 * @return Whether the type carries information.
		 */
		[[nodiscard]]
		virtual bool carriesInformation(query::Context&) const {
			return true;
		}

		[[nodiscard]]
		AbstractType toAbstractType() const {
			return CRef(this);
		}

		virtual ~AbstractTypeImpl() = default;

	protected:
		/**
		 * @brief Gets the TypeInterface of the type described by this class, excluding elements
		 * which belong to the default interface for each type. In other words, this is the part of
		 * the interface which has been declared by the user.
		 * @param ctx The Query Context necessary to deduce interfaces.
		 * @return The TypeInterface of the type described by this class.
		 */
		[[nodiscard]]
		virtual CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const = 0;

		friend struct ImplementationOf_QueryTypeInterface;

		// @TODO set this for each type and make it const.
		// @TODO make this a field in AbstractTypeImpl, set in the constructor?
		// Should be done when text representation for types is determined.
		/**
		 * @brief The text representation of this type.
		 */
		std::string representation = "UNNAMED";
	};

	class UnitAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = UnitAbstractType::KIND;

		UnitAbstractTypeImpl() { representation = "()"; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool carriesInformation(query::Context&) const override { return false; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class VoidAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = VoidAbstractType::KIND;

		VoidAbstractTypeImpl() { representation = "void"; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return false; }

		[[nodiscard]] bool carriesInformation(query::Context&) const override { return false; }

		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class ByteAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = ByteAbstractType::KIND;

		explicit ByteAbstractTypeImpl() { representation = "byte"; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return true;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class BoolAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = BoolAbstractType::KIND;

		explicit BoolAbstractTypeImpl() { representation = "bool"; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return true;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class CharAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = CharAbstractType::KIND;

		explicit CharAbstractTypeImpl() { representation = "char"; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return true;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class IntegralAbstractTypeImpl final: public AbstractTypeImpl {
		Bits                             size;
		IntegralAbstractType::Signedness signedness;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = IntegralAbstractType::KIND;

		[[nodiscard]]
		Bits getSize() const {
			return size;
		}

		explicit IntegralAbstractTypeImpl(
			const usize size, const IntegralAbstractType::Signedness signedness
		):
			  size(Bits(size)),
			  signedness(signedness) {
			if (signedness == IntegralAbstractType::Signedness::Signed)
				representation = base::strConcat("i", size);
			else
				representation = base::strConcat("u", size);
		}

		[[nodiscard]]
		IntegralAbstractType::Signedness getSignedness() const {
			return signedness;
		}

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return true;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class FloatAbstractTypeImpl final: public AbstractTypeImpl {
		Bits size;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = FloatAbstractType::KIND;

		[[nodiscard]]
		Bits getSize() const {
			return size;
		}

		explicit FloatAbstractTypeImpl(usize size): size(Bits(size)) {
			representation = base::strConcat("f", size);
		}

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return true;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class RawPointerAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = RawPointerAbstractType::KIND;

		explicit RawPointerAbstractTypeImpl(const ViewAccess access): access(access) {
			representation = "raw_pointer";
		}

		[[nodiscard]]
		ViewAccess getAccess() const {
			return access;
		}

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return true;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;

	private:
		ViewAccess access;
	};

	class PointerAbstractTypeImpl: public AbstractTypeImpl {
		ValueType<> pointee;
		ViewAccess  access;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = PointerAbstractType::KIND;

		[[nodiscard]]
		ValueType<> getPointee() const {
			return pointee;
		}

		[[nodiscard]]
		AbstractType getUnderlyingType() const {
			return pointee.getType();
		}

		[[nodiscard]]
		ViewAccess getAccess() const {
			return access;
		}

		explicit PointerAbstractTypeImpl(const ValueType<> component, const ViewAccess access):
			  pointee(component),
			  access(access) {
			representation = base::strConcat(
				viewOperator(lang_def::Keyword::Ptr, access), component.toString()
			);
		}

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return true;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class ManyPointerAbstractTypeImpl final: public PointerAbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = ManyPointerAbstractType::KIND;

		explicit ManyPointerAbstractTypeImpl(const ValueType<> component, const ViewAccess access):
			  PointerAbstractTypeImpl(component, access) {
			representation = base::strConcat(
				viewOperator(lang_def::Keyword::ManyPtr, access), component.toString()
			);
		}

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class CPointerAbstractTypeImpl final: public PointerAbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = CPointerAbstractType::KIND;

		explicit CPointerAbstractTypeImpl(const ValueType<> component, const ViewAccess access):
			  PointerAbstractTypeImpl(component, access) {
			representation = base::strConcat(
				viewOperator(lang_def::Keyword::CPtr, access), component.toString()
			);
		}

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class SliceAbstractTypeImpl final: public AbstractTypeImpl {
		ValueType<> element;
		ViewAccess  access;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		[[nodiscard]]
		ValueType<> getElementType() const {
			return element;
		}

		/**
		 * @brief Whether the elements may be written through the slice.
		 */
		[[nodiscard]]
		ViewAccess getAccess() const {
			return access;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = SliceAbstractType::KIND;

		explicit SliceAbstractTypeImpl(const ValueType<> element, const ViewAccess access):
			  element(element),
			  access(access) {
			representation = base::strConcat(
				viewOperator(lang_def::Keyword::Slice, access), element.toString()
			);
		}

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool copyCarriesRefSliceMut(query::Context&) const override {
			// A slice is deep like a reference
			return access == ViewAccess::ReadWrite;
		}

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context&) const override;
	};

	class StaticArrayAbstractTypeImpl final: public AbstractTypeImpl {
		ValueType<> element_type;
		usize       size;  // Number of elements in the array.

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = StaticArrayAbstractType::KIND;

		StaticArrayAbstractTypeImpl(const ValueType<> element, const usize size):
			  element_type(element),
			  size(size) {
			representation = base::strConcat(element.toString(), "[", base::toString(size), "]");
		}

		[[nodiscard]]
		ValueType<> getElementType() const {
			return element_type;
		}

		/**
		 * @brief Gets the compile-time constant size of the array.
		 * @return The size of the array.
		 */
		[[nodiscard]]
		usize getSize() const {
			return size;
		}

		[[nodiscard]] bool isTriviallyDestructible(query::Context& ctx) const override;
		[[nodiscard]] bool isDefaultConstructible(query::Context& ctx) const override;
		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context& ctx) const override;
		[[nodiscard]] bool isCopyable(query::Context& ctx) const override;
		[[nodiscard]] bool isTriviallyCopyable(query::Context& ctx) const override;
		[[nodiscard]] bool copyCarriesRefSliceMut(query::Context& ctx) const override;
		[[nodiscard]] bool carriesInformation(query::Context& ctx) const override;

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class TupleAbstractTypeImpl final: public AbstractTypeImpl {
		std::vector<ValueType<>> components;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = TupleAbstractType::KIND;

		[[nodiscard]]
		const std::vector<ValueType<>>& getComponents() const {
			return components;
		}

		TupleAbstractTypeImpl(std::vector<ValueType<>> components);

		[[nodiscard]] bool isTriviallyDestructible(query::Context& ctx) const override;
		[[nodiscard]] bool isDefaultConstructible(query::Context& ctx) const override;
		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context& ctx) const override;
		[[nodiscard]] bool isCopyable(query::Context& ctx) const override;
		[[nodiscard]] bool isTriviallyCopyable(query::Context& ctx) const override;
		[[nodiscard]] bool copyCarriesRefSliceMut(query::Context& ctx) const override;

		/**
		 * @brief A tuple carries information when at least one of its components does. A
		 * reference or a box component always does, as it is stored as a pointer. So `((), ())`
		 * carries no information, like `()`, while `((), i32)` and `(ref (), ())` do.
		 */
		[[nodiscard]] bool carriesInformation(query::Context& ctx) const override;

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class FunctionAbstractTypeImpl final: public AbstractTypeImpl {
		std::vector<ValueType<>> parameter_types;
		ValueType<>              result_type;
		bool                     pure;
		FunctionKind             function_kind;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = FunctionAbstractType::KIND;

		[[nodiscard]]
		const std::vector<ValueType<>>& getParameterTypes() const {
			return parameter_types;
		}

		[[nodiscard]]
		ValueType<> getResult() const {
			return result_type;
		}

		[[nodiscard]]
		bool isPure() const {
			return pure;
		}

		[[nodiscard]]
		FunctionKind getFunctionKind() const {
			return function_kind;
		}

		FunctionAbstractTypeImpl(
			std::vector<ValueType<>> parameter_types,
			ValueType<>              result_type,
			bool                     pure          = false,
			FunctionKind             function_kind = FunctionKind::Raw
		);

		/**
		 * @brief Function values are only pointers to the code of a function, so destroying them is
		 * a no-op.
		 */
		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		/**
		 * @brief Function types are not default constructible, cause what even is a default function?
		 */
		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		/**
		 * @brief Function types are copyable, as they require a pointer/closure copy.
		 */
		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		/**
		 * @brief Function values are only pointers to the code of a function, so copying them is a
		 * pointer copy.
		 */
		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	/** @TODO:
	 * Memory padding
	 * Dynamic "what am I?" information size based on input vector
	 * Sort variant types, so that var(A, B) = var(B, A)?
	 */
	class VariantAbstractTypeImpl final: public AbstractTypeImpl {
		std::vector<ValueType<>> underlying_types;
		/**
		 * @brief If true then this variant is a different type and is visible to the user as an
		 * optional. This doesn't change the lower layers in any way.
		 */
		bool represents_optional;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = VariantAbstractType::KIND;

		/**
		 * @brief Creates a variant of the given alternatives.
		 * @param represents_optional Marks the variant as the optional `?T`, in which case
		 * @p variant_types have to be exactly the value type `T` followed by the `None` type. The
		 * alternatives of an optional keep this order, so `None` is always the second one.
		 */
		VariantAbstractTypeImpl(
			query::Context&                 ctx,
			const std::vector<ValueType<>>& variant_types,
			bool                            represents_optional
		);

		[[nodiscard]]
		const std::vector<ValueType<>>& getUnderlyingTypes() const {
			return underlying_types;
		}

		[[nodiscard]]
		bool representsOptionalType() const {
			return represents_optional;
		}

		/**
		 * @brief The type `T` held by the optional `?T`, which is always its first alternative.
		 * @pre representsOptionalType()
		 */
		[[nodiscard]]
		const ValueType<>& getOptionalValueType() const {
			CORE_ASSERT(represents_optional, "Only an optional type holds an optional value type.");
			return underlying_types.front();
		}

		[[nodiscard]]
		ValueType<> getMember(const usize idx) const {
			return underlying_types[idx];
		}

		[[nodiscard]] bool isTriviallyDestructible(query::Context& ctx) const override;
		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override;
		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override;
		[[nodiscard]] bool isCopyable(query::Context& ctx) const override;
		[[nodiscard]] bool isTriviallyCopyable(query::Context& ctx) const override;
		[[nodiscard]] bool copyCarriesRefSliceMut(query::Context& ctx) const override;

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class ClassAbstractTypeImpl final: public AbstractTypeImpl {
		compiler::helios::SymID symbol;

	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = ClassAbstractType::KIND;

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;

		explicit ClassAbstractTypeImpl(compiler::helios::SymID symbol);

		[[nodiscard]]
		compiler::helios::SymID getSymbol() const {
			return symbol;
		}

		[[nodiscard]]
		compiler::helios::SymbolABI getABI(query::Context& ctx) const;

		[[nodiscard]]
		base::Optional<ClassAbstractType> getBaseClassType(query::Context& ctx) const;

		[[nodiscard]]
		base::Optional<compiler::helios::SymID> getBaseClassSymbol(query::Context& ctx) const {
			return getBaseClassType(ctx).map([](ClassAbstractType class_info) {
				return class_info.getSymbol();
			});
		}

		// @TODO: change return type to InterfaceInfo when interface type is created.
		[[nodiscard]]
		std::vector<ClassAbstractType> getImplementedInterfaceTypes(query::Context& ctx) const;

		[[nodiscard]]
		std::vector<compiler::helios::SymID> getImplementedInterfaceSymbols(
			query::Context& ctx
		) const;

		[[nodiscard]] bool isTriviallyDestructible(query::Context& ctx) const override;
		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override;
		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override;
		[[nodiscard]] bool isCopyable(query::Context&) const override;
		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override;
		[[nodiscard]] bool copyCarriesRefSliceMut(query::Context& ctx) const override;
		[[nodiscard]] bool carriesInformation(query::Context& ctx) const override;

	private:
		/**
		 * @brief The data of the class the type describes, holding its interface and the
		 * properties precomputed from it.
		 */
		[[nodiscard]]
		CRef<compiler::helios::ClassSymbolData> classSymbolData(query::Context& ctx) const;
	};

	class NamespaceAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = NamespaceAbstractType::KIND;

		NamespaceAbstractTypeImpl() = default;

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return false; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class ModuleAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = ModuleAbstractType::KIND;

		ModuleAbstractTypeImpl() = default;

		/**
		 * @brief Panics: no one calls it currently.
		 */
		[[nodiscard]] bool isTriviallyDestructible(query::Context& ctx) const override;

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return false; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class MetaAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = MetaAbstractType::KIND;

		explicit MetaAbstractTypeImpl() { representation = "type"; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		/**
		 * @brief Meta type is default constructible with a `void` type.
		 */
		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return true; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class ImportAbstractTypeImpl final: public AbstractTypeImpl {
	public:
		[[nodiscard]]
		Kind getKind() const override {
			return STATIC_KIND;
		}

		/**
		 * @brief The Kind of types described by objects of this class.
		 */
		static constexpr Kind STATIC_KIND = ImportAbstractType::KIND;

		explicit ImportAbstractTypeImpl() = default;

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return false; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};

	class TypeTemplateAbstractTypeImpl final: public AbstractTypeImpl {
		using Source = TypeTemplateAbstractType::Source;

		Source source;

	public:
		static constexpr Kind STATIC_KIND = TypeTemplateAbstractType::KIND;

		[[nodiscard]] Kind getKind() const override { return STATIC_KIND; }

		TypeTemplateAbstractTypeImpl(Source source): source(source) {
			representation = base::strConcat("Type template: ", name(source).str());
		}

		[[nodiscard]] Source getSource() const { return source; }

		[[nodiscard]] bool carriesInformation(query::Context&) const override { return true; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return false; }

		CRef<TypeInterface> getDeclaredInterface(query::Context&) const override;
	};

	class TemplateDeductionPlaceholderAbstractTypeImpl final: public AbstractTypeImpl {
		using PlaceholderKind = TemplateDeductionPlaceholderAbstractType::PlaceholderKind;

		compiler::helios::SymID template_symbol;
		usize                   parameter_index;
		PlaceholderKind         placeholder_kind;

	public:
		static constexpr Kind STATIC_KIND = TemplateDeductionPlaceholderAbstractType::KIND;

		[[nodiscard]] Kind getKind() const override { return STATIC_KIND; }

		TemplateDeductionPlaceholderAbstractTypeImpl(
			compiler::helios::SymID template_symbol,
			usize                   parameter_index,
			PlaceholderKind         placeholder_kind
		):
			  template_symbol(template_symbol),
			  parameter_index(parameter_index),
			  placeholder_kind(placeholder_kind) {
			const auto* ref_kind = std::get_if<TemplateDeductionPlaceholderAbstractType::RefKind>(
				&this->placeholder_kind
			);
			representation = base::strConcat(
				"<template_deduction_placeholder ",
				name(template_symbol).str(),
				"#",
				std::to_string(parameter_index),
				ref_kind != nullptr ? " " + ref_kind->operand.toString() : "",
				">"
			);
		}

		[[nodiscard]] compiler::helios::SymID getTemplate() const { return template_symbol; }

		[[nodiscard]] usize getParameterIndex() const { return parameter_index; }

		[[nodiscard]] const PlaceholderKind& getPlaceholderKind() const { return placeholder_kind; }

		[[nodiscard]] bool isTriviallyDestructible(query::Context&) const override { return true; }

		[[nodiscard]] bool isDefaultConstructible(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyZeroInitializable(query::Context&) const override {
			return false;
		}

		[[nodiscard]] bool isCopyable(query::Context&) const override { return false; }

		[[nodiscard]] bool isTriviallyCopyable(query::Context&) const override { return false; }

		[[nodiscard]]
		CRef<TypeInterface> getDeclaredInterface(query::Context& ctx) const override;
	};
}
