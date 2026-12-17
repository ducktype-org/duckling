// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file value_category.hpp
 * @brief Value category definition.
 *
 * Value category describes properties of the value that are not directly tied to its type.
 * Every ExpressionType has a ValueCategory object associated with it.
 */

#pragma once

#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/view_access.hpp>

#include <base/extend_cpp/flag.hpp>
#include <base/extend_cpp/stringifyable_enum.hpp>
#include <base/types/bit256.hpp>

#include <hashing/hash.hpp>

#include <algorithm>
#include <cstdint>
#include <string>

// There used to be "Identifiable" category, but it is now replaced with "Local" and "Global"
// Maybe in the future we want to bring back "Identifiable" and make a struct to keep more
// information
/**
 * @brief Primary category describes source of the value.
 */
MAKE_STRINGIFYABLE_ENUM(compiler::tsh, uint8_t, PrimaryCategory,
	/// Product of expression evaluation. An owned rvalue.
	Temporary,
	/// A local variable. An owned lvalue.
	Local,
	/// A global variable. A non-owned lvalue.
	Global,
	/// A value written explicitly in the code. A non-owned rvalue.
	Literal,
	/// A location reached by dereferencing a pointer/reference/box. A non-owned lvalue. It may be
	/// read or assigned to, but not moved out of, because this expression does not own the pointee.
	Dereferenced
)

/**
 * @brief Whether a place may be written to.
 *
 * It is a property of a place, not of a type. A declaration gives it to the place of its symbol
 * (`let` and `const` are Immutable) and every expression that denotes a place carries it in its
 * ValueCategory.
 *
 * @note The order here is important. They are sorted from most to the least permissive.
 */
MAKE_STRINGIFYABLE_ENUM(compiler::tsh, uint8_t, PlaceAccess,
	/// The place may be written to.
	Mutable,
	/// The place may not be written to.
	Immutable,
	/// The place is reached through a read-only view. It may not be written and the references
	/// and slices held in it can't be written as well (references and slices are deeply
	/// immutable). Pointers, on the other hand, are shallow, which means pointers which are
	/// `BehindReadOnlyView` can still be written to (if their access allows it).
	///
	/// @note This is not used in SymbolType. It only exists when describing expressions.
	BehindReadOnlyView
)

namespace compiler::tsh {
	/**
	 * @brief Combines two `PlaceAccess`es. Used when accessing a component of a place, like a class
	 * field or an element of an array. The component may be written to only if both the whole place
	 * and the component may be.
	 */
	[[nodiscard]]
	constexpr PlaceAccess combinePlaceAccess(const PlaceAccess owner, const PlaceAccess part) {
		return std::max(owner, part);
	}

	/**
	 * @brief The mutability of a place when we reach it through a view. If we reach it through a
	 * mutable view type (`ref mut T`, `ptr mut T`, etc.) then it's mutable. Otherwise it's
	 * behind a read-only view and nothing can be modified from it.
	 */
	[[nodiscard]]
	constexpr PlaceAccess placeAccessThroughView(const ViewAccess view_access) {
		return view_access == ViewAccess::ReadWrite ? PlaceAccess::Mutable
		                                            : PlaceAccess::BehindReadOnlyView;
	}

	/**
	 * @brief The right of a view when we reference a value. If the value was mutable then the view
	 * type is writable, otherwise it's read-only.
	 */
	[[nodiscard]]
	constexpr ViewAccess viewAccessOfPlace(const PlaceAccess place_access) {
		return place_access == PlaceAccess::Mutable ? ViewAccess::ReadWrite : ViewAccess::ReadOnly;
	}

	/**
	 * @brief Get the primary category of a symbol: Local or Global, or Literal for a function (its
	 * address).
	 * @param ctx The query context, needed to distinguish local variables from global ones.
	 * @param symbol The symbol in question.
	 * @return The symbol's primary category.
	 */
	PrimaryCategory primaryCategoryOfSymbol(query::Context& ctx, compiler::helios::SymID symbol);
}

/**
 * @brief Flags describing what may be done with a value.
 * Each `ValueCategory` carries an `allows_semantic` set (what may be done) and a `force_semantic`
 * set (what must be done).
 *
 * - **MOVE**    The value is owned by the current scope, so ownership may be moved out of it. True
 * 				 for `Temporary` and `Local`. Set in `force_semantic` by the `move` operator.
 * - **COPY**    The value may be copied. Set for every category, because whether a copy
 *               is possible is a property of the AbstractType::isCopyable, not of the value
 * category.
 * - **REINIT**  The value is an addressable storage location that may be re-assigned - lvalue. True
 * 				 for `Local` and `Global`.
 * - **USE**     The value may be read. Currently set for every category.
 * - **DESTROY** The value's destructor runs at the end of the current scope. Currently set for
 * owned values and literals.
 * - **REFERENCE** The value can be taken address of (MIR), meaning reference of or pointer of (HOUT).
 */
MAKE_FLAG_TYPE(compiler::tsh, ValueSemanticsOptions, ValueSemantics,
	MOVE,
	COPY,
	REINIT,
	USE,
	REFERENCE,
	DESTROY
)

namespace compiler::tsh {
	/**
	 * @brief Describes properties of a value that are independent of its type. Like:
	 * - Where it came from - PrimaryCategory
	 * - What may/must be done with it - ValueSemantics.
	 * - Whether the place it denotes may be written to - PlaceAccess.
	 */
	class ValueCategory {
		using enum ValueSemanticsOptions;

		/**
		 * Primary category of a value.
		 */
		PrimaryCategory category;
		/**
		 * If a value is pure it is guaranteed to not be changed behind the scenes.
		 */
		bool is_pure{ false };
		/**
		 * Allowed semantics describe what can be done with a value.
		 */
		ValueSemantics allows_semantic{ MOVE | COPY | REINIT | USE | DESTROY };
		/**
		 * Forced semantics describe what must be done with a value. Currently only the `MOVE` flag
		 * is used, others may be redundant.
		 */
		ValueSemantics force_semantic{};
		/**
		 * Whether the place with this ValueCategory may be written to.
		 */
		PlaceAccess place_access{ PlaceAccess::Mutable };

	public:
		// It is not obvious what the default value category should be,
		// so the default constructor is disabled.
		ValueCategory() = delete;

		explicit ValueCategory(const PrimaryCategory&);

		ValueCategory(
			PrimaryCategory category,
			bool            is_pure,
			ValueSemantics  allows_semantic,
			ValueSemantics  force_semantic
		);

		[[nodiscard]]
		ValueCategory withForceSemantics(const ValueSemantics new_force_semantic) const {
			ValueCategory copy  = *this;
			copy.force_semantic = new_force_semantic;
			return copy;
		}

		[[nodiscard]]
		ValueCategory withDisabled(ValueSemantics disabled) const {
			ValueCategory copy = *this;
			copy.allows_semantic -= disabled;
			copy.force_semantic -= disabled;
			return copy;
		}

		[[nodiscard]]
		ValueCategory withPlaceAccess(const PlaceAccess new_place_access) const {
			ValueCategory copy = *this;
			copy.place_access  = new_place_access;
			return copy;
		}

		/**
		 * A simple getter for place_access.
		 */
		[[nodiscard]]
		PlaceAccess getPlaceAccess() const {
			return place_access;
		}

		/**
		 * @brief Whether the place may be written to in the mutability sense.
		 */
		[[nodiscard]]
		bool isMutable() const {
			return place_access == PlaceAccess::Mutable;
		}

		/**
		 * A simple getter for category.
		 */
		[[nodiscard]]
		PrimaryCategory getCategory() const {
			return category;
		}

		/**
		 * A simple getter for is_pure.
		 */
		[[nodiscard]]
		bool isPure() const {
			return is_pure;
		}

		/**
		 * A simple getter for allows_semantic.
		 */
		[[nodiscard]]
		ValueSemantics getAllowsSemantic() const {
			return allows_semantic;
		}

		/**
		 * A simple getter for force_semantic.
		 */
		[[nodiscard]]
		ValueSemantics getForceSemantic() const {
			return force_semantic;
		}

		/**
		 * @brief Whether the value is an addressable location that may be re-assigned - an lvalue.
		 *
		 * True for Locals, Globals and Dereferenced.
		 */
		[[nodiscard]]
		bool canBeAssignedTo() const {
			return allows_semantic.contains(REINIT);
		}

		/**
		 * @brief Whether a reference to the value may be formed, i.e. it has an address.
		 * Implemented separately from `canBeAssignedTo` since those two may diverge in the future
		 * (for example allowing const reference to temporaries).
		 */
		[[nodiscard]]
		bool addressable() const {
			return allows_semantic.contains(REFERENCE);
		}

		/**
		 * @brief Whether the value is a valid operand of the explicit `move` operator.
		 *
		 * An owned lvalue, i.e. a Local.
		 */
		[[nodiscard]]
		bool isMovableFrom() const {
			return allows_semantic.contains(MOVE);
		}

		/**
		 * @brief Whether the value must be moved (e.g. the explicit `move` operator forces it).
		 */
		[[nodiscard]]
		bool mustMove() const {
			return force_semantic.contains(MOVE);
		}

		/**
		 * Compares value categories in terms of what might be done with values they describe.
		 * @param other Value category to compare
		 * @return Whether the other value category is contained in this value category.
		 */
		[[nodiscard]]
		bool contains(const ValueCategory& other) const {
			// `this` must allow everything `other` allows, and force no more than `other` forces.
			return allows_semantic.contains(other.allows_semantic)
			    && other.force_semantic.contains(force_semantic) && (!is_pure || other.is_pure);
		}

		auto operator<=>(const ValueCategory& other) const = default;

		/**
		 * @brief A human readable description of the value category.
		 */
		[[nodiscard]] std::string toString() const;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const {
			return hashing::justHash<hashing::SHA256>(
				category, is_pure, allows_semantic, force_semantic, place_access
			);
		}

		friend constexpr void addToHash(
			hashing::hash_algorithm auto& h, const ValueCategory& vc
		) noexcept {
			addToHash(h, vc.queryUnstablePerfectHash());
		}
	};
}
