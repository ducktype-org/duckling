// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/config/target_info.hpp>
#include <base/preproc/ladder.hpp>

#include <cstddef>
#include <type_traits>
#include <utility>

/**
 * @file
 * @brief How many clauses an aggregate's braces take, probed without naming a single member.
 * @details The count `base/comptime/member_walk.hpp` needs to pick a rung: it is what a
 * structured binding has to spell out, and C++23 has no other way to ask for it.
 */

namespace base {

	/** @brief What ELIDED_ARITY_V answers when no clause count compiled at all. */
	inline constexpr ::std::size_t NO_ARITY = static_cast<::std::size_t>(-1);

	namespace internal {

#if BASE_TARGET_COMPILER_CLANG
	// Clang reports Wundefined-inline for the conversion operators below although they are only
	// ever named in unevaluated contexts: it counts being CHOSEN by overload resolution as being
	// used. `consteval` does not change that, so the warning is silenced exactly here.
	#pragma clang diagnostic push
	#pragma clang diagnostic ignored "-Wundefined-inline"
#endif
		/**
		 * @brief the counting probe
		 * @details Converts to anything, and is deliberately never defined: it appears only in
		 * unevaluated contexts. Two operators, because a prvalue cannot bind a non-const lvalue
		 * reference - without the second one, a `T&` field would stop the scan early:
		 *   - `operator T()` yields a prvalue, so a member with no copy or move constructor is
		 *     still initialized from it directly;
		 *   - `operator T&()` reaches a `T&` member. It is `volatile` only to rank below the
		 *     first one: for any other member both would fit, and the less cv-qualified object
		 *     parameter wins. It cannot return `T&&` instead - that is an xvalue, which would
		 *     need the member's move constructor.
		 *
		 * The index is there only to give a pack something to expand over: `AnyInit<I>{}...`.
		 */
		template<::std::size_t = 0>
		struct AnyInit final {
			template<class T>
			consteval operator T() const;  // NOT defined, on purpose

			template<class T>
			consteval operator T&() const volatile;  // NOT defined, on purpose
		};

		/** @brief Converts to nothing except a base of T - see HAS_BASE_V. */
		template<class T>
		struct BaseInit final {
			template<class U>
			requires(!::std::is_same_v<U, T> && ::std::is_base_of_v<U, T>)
			consteval operator U() const;  // NOT defined, on purpose
		};
#if BASE_TARGET_COMPILER_CLANG
	#pragma clang diagnostic pop
#endif

		/**
		 * @brief one probe, and why one is enough
		 * @details T{ p, p, p } - the largest N that compiles is the field count. Each clause
		 * COPY-INITIALIZES its member, which is the context where a conversion function is a
		 * first-class path, so the probe reaches a member whatever its constructors look like.
		 * A clause in BRACES would have to go through the member's copy constructor instead,
		 * and that is where compilers part company - hence one probe, unbraced.
		 *
		 * A braced clause is copy-LIST-initialization, and there GCC and Clang disagree: GCC also
		 * lets the member's copy/move constructor be reached through the conversion (CWG 1467 /
		 * 2076), so a member with a converting constructor or no move comes out ambiguous, while
		 * Clang refuses to bind a `T&` member to `{ p }`.
		 *
		 * THE PRICE IS C ARRAYS. An unbraced clause is subject to brace elision, and nothing
		 * converts to `int[3]` (`operator T&` gives `int(&)[3]`, and an array cannot be
		 * copy-initialized from an array), so an array field consumes one clause PER ELEMENT
		 * and the count comes out too large.
		 */
		template<class T, ::std::size_t... I>
		consteval bool initWith(::std::index_sequence<I...>) {
			return requires { T{ AnyInit<I>{}... }; };
		}

		/**
		 * @brief the scan
		 * @details The valid clause counts form ONE CONTIGUOUS RUN, so the largest valid N is
		 * found by walking up and stopping one past the last success. Best carries that
		 * success as a template argument, because only a template argument can drive the `if
		 * constexpr` that stops. A recursion and not a fold: a fold instantiates the probe over
		 * the whole range for every type, while the scan spends about as many as the type has
		 * fields.
		 */
		template<class T, ::std::size_t N, ::std::size_t Best>
		consteval ::std::size_t scanArity() {
			if constexpr (N > LADDER_MAX + 1)
				return Best;
			else if constexpr (initWith<T>(::std::make_index_sequence<N>{}))
				return scanArity<T, N + 1, N>();         // keep going
			else if constexpr (Best != NO_ARITY)
				return Best;                             // one past the top
			else
				return scanArity<T, N + 1, NO_ARITY>();  // nothing has fit yet
		}

		/** @brief Every one of the clauses in braces - see ACCEPTS_ANY_LENGTH_V. */
		template<class T, ::std::size_t... I>
		consteval bool listInitWith(::std::index_sequence<I...>) {
			return requires { T{ { AnyInit<I>{} }... }; };
		}

		/** @brief The base probe in the first clause, and every remaining element filled. */
		template<class T, ::std::size_t... I>
		consteval bool baseFirst(::std::index_sequence<I...>) {
			return requires { T{ BaseInit<T>{}, AnyInit<I>{}... }; };
		}

	}  // namespace internal

	/**
	 * @brief The most unbraced clauses T's braces accept, or NO_ARITY when none do.
	 * @details Probed one PAST the ladder's limit on purpose. A type whose braces accept any
	 * number of clauses - a std::initializer_list constructor - never stops, and reporting
	 * LADDER_MAX + 1 tells it apart from a type that genuinely has LADDER_MAX fields.
	 */
	template<class T>
	inline constexpr ::std::size_t ELIDED_ARITY_V = internal::scanArity<T, 0, NO_ARITY>();

	/**
	 * @brief "Are these braces a LIST?" A constructor stops at its own arity, an
	 * initializer_list constructor never does.
	 * @note It costs LADDER_MAX + 1 clauses, so ask it only where the answer is needed.
	 */
	template<class T>
	inline constexpr bool ACCEPTS_ANY_LENGTH_V
	    = internal::listInitWith<T>(::std::make_index_sequence<LADDER_MAX + 1>{});

	namespace internal {

		/**
		 * @brief The base probe alone first: it is cheap and needs no field count. It fails when a
		 * later element cannot be value-initialized - a reference, a type with no default
		 * constructor - so then every remaining element gets a clause of its own, which takes
		 * the count. A count that is unknown or zero answers "no base", as the probe alone did.
		 */
		template<class T>
		consteval bool hasBase() {
			if constexpr (requires { T{ BaseInit<T>{} }; })
				return true;
			else {
				constexpr ::std::size_t N = ELIDED_ARITY_V<T>;
				if constexpr (N == NO_ARITY || N == 0)
					return false;
				else
					return baseFirst<T>(::std::make_index_sequence<N - 1>{});
			}
		}

	}  // namespace internal

	/**
	 * @brief Whether the aggregate T has a base class.
	 * @details Aggregate initialization treats a base class as an ELEMENT - D{ B{1}, 2 } - while
	 * a structured binding sees only data members, so a base silently makes ELIDED_ARITY_V
	 * wrong. Detected the way Boost.PFR does it: if the first element accepts a probe that
	 * converts to nothing but a base of T, the first element is a base.
	 * @note Shares the PFR approach's blind spot: a first MEMBER whose constructor template
	 * accepts anything (`std::any`) swallows the probe, and the answer is a false "yes".
	 */
	template<class T>
	inline constexpr bool HAS_BASE_V = internal::hasBase<T>();

}  // namespace base
