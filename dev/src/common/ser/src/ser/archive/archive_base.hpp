// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/comptime/type_list.hpp>
#include <base/comptime/type_traits.hpp>
#include <base/except/exceptions.hpp>
#include <base/misc/no_unique_address.hpp>

#include <ser/config.hpp>
#include <ser/pool/context.hpp>

#include <cstddef>
#include <type_traits>

namespace ser::internal {

	/**
	 * @brief Everything ser::Out and ser::In hold in common: the stream position, the depth
	 * counter and the context. It exists so that the answer to
	 * "how is the context stored" lives in exactly one place instead of six.
	 */
	template<class Ctx>
	class ArchiveBase {
		/**
		 * @brief Empty contexts are stored by value, so NO_UNIQUE_ADDRESS can make them cost
		 * nothing.
		 * @note A non-empty context is borrowed from the caller, so the archive stores its address
		 * instead of a copy - a copied pool would diverge from the one finish() flushes - and the
		 * context must outlive the archive. The choice is based on emptiness, not POOL_COUNT: a
		 * stateful context with zero pools still has state that must be preserved.
		 */
		using CtxStorage = ::std::conditional_t<::std::is_empty_v<Ctx>, Ctx, Ctx*>;

	public:
		using ContextType = Ctx;

		/**
		 * @brief The current offset, in bytes, into the BUFFER - not into the message.
		 * @details For ser::Out on a growable buffer that already holds bytes the two differ: a
		 * fresh archive starts after them. Keeping buffer offsets is what makes an error
		 * position point at the byte that failed, and setPosition() takes them too.
		 */
		[[nodiscard]] constexpr ::std::size_t position() const noexcept { return pos; }

		/** @brief How deep the data-dependent recursion currently is. */
		[[nodiscard]] constexpr ::std::size_t depth() const noexcept { return nesting; }

		/**
		 * @brief Enters one more level of data-dependent recursion.
		 * @return false, without entering, once ConfigGlobal::MAX_DEPTH is reached.
		 */
		[[nodiscard]] constexpr bool pushDepth() noexcept {
			if (nesting >= ConfigGlobal::MAX_DEPTH) return false;
			++nesting;
			return true;
		}

		/**
		 * @brief Leaves the level entered by the matching pushDepth().
		 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
		 */
		constexpr void popDepth() {
			CORE_ASSERT(nesting != 0, "ser: ArchiveBase::popDepth: unbalanced depth guard");
			--nesting;
		}

		/**
		 * @brief The pool of type P in the context.
		 * @details A static_assert and not `= delete("...")`: a deleted function with a message is
		 * C++26 (P2573), which GCC 14 rejects and Clang only accepts as an extension.
		 */
		template<class P>
		P& pool() {
			static_assert(
				::base::DEPENDENT_FALSE_V<P>,
				"ser: this archive has no pools. Pools are not implemented yet; leave the "
				"context parameter at its default, ser::NoContext."
			);
		}

	protected:
		/** @brief The current offset into the buffer - see position(). */
		::std::size_t pos = 0;

		/**
		 * @brief Only an empty context can be conjured out of nothing. A stateful one has to be
		 * passed in, or ctx would be a null pointer.
		 */
		constexpr ArchiveBase() noexcept requires(::std::is_empty_v<Ctx>) = default;

		constexpr explicit ArchiveBase(Ctx& c) noexcept: ctx(storageOf(c)) {}

		/** @brief The one place in the library that knows how the context is stored. */
		[[nodiscard]] constexpr Ctx& context() noexcept {
			if constexpr (::std::is_empty_v<Ctx>)
				return ctx;
			else
				return *ctx;
		}

	private:
		/** @brief What the constructor stores for @p c - see CtxStorage. */
		[[nodiscard]] static constexpr CtxStorage storageOf(Ctx& c) noexcept {
			if constexpr (::std::is_empty_v<Ctx>)
				return c;
			else
				return &c;
		}

		/** @brief How many pushDepth() calls have not been matched by popDepth() yet. */
		::std::size_t nesting = 0;

		/** @brief The context - by value when empty, borrowed by address otherwise. */
		NO_UNIQUE_ADDRESS CtxStorage ctx{};
	};

}  // namespace ser::internal
