// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

/**
 * @file
 * @brief Which hook level owns a type - the one answer every path through `ser` shares.
 * @details A type can describe its own format at three levels: a `ser::Serializer<T>`
 * specialization, hooks in the class, and hooks found by ADL. The first level that declares ANY
 * hook owns the type, for EVERY operation: writing, filling an existing object, building a new
 * one, the minimum size used by the length check, and the schema hash. A hook at a later level
 * is never consulted - otherwise one operation could take the trait and another the in-class
 * hook, and the two would read different formats without a word (a `serMake` in the class used
 * to outrank a `Serializer<T>::read` when building, for one).
 *
 * A type that has an owner is never taken apart field by field either: the hooks are allowed to
 * be the only thing that understands the fields.
 */

#include <ser/archive/in.hpp>
#include <ser/archive/out.hpp>
#include <ser/internal/access_detect.hpp>

#include <cstddef>
#include <cstdint>
#include <span>

namespace ser::internal {

	/** @brief Where a type's hooks live. `None` means no level declares any. */
	enum class HookLevel : ::std::uint8_t { None, Trait, Member, Adl };

	/** @brief Any form of hook, in either direction, at level @p L. */
	template<class L, class T, class Ar>
	inline constexpr bool LVL_ANY_V
		= LVL_WRITE_V<L, T, Ar> || LVL_VISIT_WRITE_V<L, T, Ar> || LVL_READ_V<L, T, Ar>
	   || LVL_VISIT_READ_V<L, T, Ar> || LVL_MAKE_V<L, T, Ar>;

	/** @brief The first level that declares any hook - see the file comment. */
	template<class T, class Ar>
	consteval HookLevel hookOwner() {
		if constexpr (LVL_ANY_V<Access::TraitHooks, T, Ar>)
			return HookLevel::Trait;
		else if constexpr (LVL_ANY_V<Access::MemberHooks, T, Ar>)
			return HookLevel::Member;
		else if constexpr (LVL_ANY_V<AdlHooks, T, Ar>)
			return HookLevel::Adl;
		else
			return HookLevel::None;
	}

	template<class T, class Ar>
	inline constexpr HookLevel HOOK_OWNER_V = hookOwner<T, Ar>();

	/** @brief Whether some level owns the type. */
	template<class T, class Ar>
	inline constexpr bool HAS_HOOK_OWNER_V = HOOK_OWNER_V<T, Ar> != HookLevel::None;

	/** @brief The level tag dispatch asks the HAS_*_V detectors with. */
	template<HookLevel L>
	struct LevelTag;

	template<>
	struct LevelTag<HookLevel::Trait> {
		using type = Access::TraitHooks;
	};

	template<>
	struct LevelTag<HookLevel::Member> {
		using type = Access::MemberHooks;
	};

	template<>
	struct LevelTag<HookLevel::Adl> {
		using type = AdlHooks;
	};

	/** @brief Whether the owning level can write the type: a write hook or a visit. */
	template<class T, class Ar>
	consteval bool ownerWrites() {
		constexpr HookLevel L = HOOK_OWNER_V<T, Ar>;
		if constexpr (L == HookLevel::None)
			return false;
		else
			return LVL_WRITE_V<typename LevelTag<L>::type, T, Ar>
			    || LVL_VISIT_WRITE_V<typename LevelTag<L>::type, T, Ar>;
	}

	/** @brief Whether the owning level can read the type back: read, visit or make. */
	template<class T, class Ar>
	consteval bool ownerReads() {
		constexpr HookLevel L = HOOK_OWNER_V<T, Ar>;
		if constexpr (L == HookLevel::None)
			return false;
		else
			return LVL_READ_V<typename LevelTag<L>::type, T, Ar>
			    || LVL_VISIT_READ_V<typename LevelTag<L>::type, T, Ar>
			    || LVL_MAKE_V<typename LevelTag<L>::type, T, Ar>;
	}

	/** @brief Whether the owning level can BUILD the type: a make hook. */
	template<class T, class Ar>
	consteval bool ownerMakes() {
		constexpr HookLevel L = HOOK_OWNER_V<T, Ar>;
		if constexpr (L == HookLevel::None)
			return false;
		else
			return LVL_MAKE_V<typename LevelTag<L>::type, T, Ar>;
	}

	/** @brief Whether the owning level can FILL an existing object: read or visit. */
	template<class T, class Ar>
	consteval bool ownerFills() {
		constexpr HookLevel L = HOOK_OWNER_V<T, Ar>;
		if constexpr (L == HookLevel::None)
			return false;
		else
			return LVL_READ_V<typename LevelTag<L>::type, T, Ar>
			    || LVL_VISIT_READ_V<typename LevelTag<L>::type, T, Ar>;
	}

	template<class T, class Ar>
	inline constexpr bool OWNER_MAKES_V = ownerMakes<T, Ar>();

	template<class T, class Ar>
	inline constexpr bool OWNER_FILLS_V = ownerFills<T, Ar>();

	/**
	 * @brief The pairing rule, asked of the OWNING level. checkHooks asks it across all levels;
	 * this is the stricter half: the level that owns the type must carry both directions itself,
	 * since a hook at a later level is never consulted. Quiet when checkHooks has already
	 * reported a hook that is being ignored.
	 */
	template<class T, class Ar>
	constexpr void checkOwnerLevel() {
		if constexpr (HAS_HOOK_OWNER_V<T, Ar> && !NONGENERIC_ANY_HOOK_V<T, Ar>
		              && HAS_ANY_WRITE_HOOK_V<T, Ar> && HAS_ANY_READ_HOOK_V<T, Ar>) {
			static_assert(
				ownerWrites<T, Ar>(),
				"ser: this type's hooks are split across levels - the first level that has any "
				"hook (ser::Serializer<T>, then the class, then ADL) owns the type, and it has no "
				"write hook. Hooks at a later level are never consulted. Put the write side next "
				"to the read side."
			);
			static_assert(
				ownerReads<T, Ar>(),
				"ser: this type's hooks are split across levels - the first level that has any "
				"hook (ser::Serializer<T>, then the class, then ADL) owns the type, and it has no "
				"read or make hook. Hooks at a later level are never consulted. Put the read side "
				"next to the write side."
			);
		}
	}

	/**
	 * @brief The canonical archives for a question asked with no archive at hand - the minimum
	 * size and the schema hash. The same shape ReaderFor/WriterFor build.
	 */
	template<class Ctx>
	using CanonicalWriter = Out<::std::span<::std::byte>, Ctx>;

}  // namespace ser::internal
