// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

/**
 * @file
 * @brief the length prefix, and the three checks that must precede any allocation
 * @details The prefix is attacker-controlled data, so `n` is not a count until it has been checked
 * against something real - and getting the ORDER wrong is the difference between an error
 * code and an out-of-memory.
 *
 *   1. n does not fit in size_t                -> SizeOverflow  (the cast below)
 *   2. n * MIN_SERIALIZED_SIZE_V<E> overflows  -> SizeOverflow  (the multiply itself)
 *   3. that many bytes are not there           -> Truncated     (what the stream can hold)
 *
 * Only then may a caller reserve or resize - and only when MIN_SERIALIZED_SIZE_V<E> > 0,
 * because only then is n backed by the input: the allocation is at most remaining() *
 * sizeof(E) / MIN_SERIALIZED_SIZE_V<E>. An element that may occupy no bytes leaves n
 * backed by nothing, so it is taken from the archive's zero-size budget instead
 * (ArchiveBase::spendZeroSize, MessageSize when it runs out) and the container grows as
 * elements are actually read - see PREALLOCATE_V.
 */

#include <base/numeric/numeric_utils.hpp>
#include <base/numeric/overflow.hpp>

#include <ser/concepts.hpp>
#include <ser/config.hpp>
#include <ser/errc.hpp>
#include <ser/internal/dispatch_fwd.hpp>
#include <ser/traits.hpp>

#include <cstddef>
#include <utility>

namespace ser::internal {

	using LengthType = ConfigGlobal::SizeType;

	/**
	 * @brief Whether a container of E may reserve or resize to the length up front: only when
	 * readLength has bounded the length by the input.
	 */
	template<class E>
	inline constexpr bool PREALLOCATE_V = MIN_SERIALIZED_SIZE_V<E> > 0;

	/** @brief The write side takes from the same budget, so what is written reads back. */
	template<class E, Writer Ar>
	constexpr Errc writeLength(Ar& ar, ::std::size_t n) {
		if constexpr (!PREALLOCATE_V<E>) {
			if (!ar.spendZeroSize(n)) return Errc::MessageSize;
		}
		return dispatchWrite<LengthType>(ar, static_cast<LengthType>(n));
	}

	template<class E, Reader Ar>
	constexpr Errc readLength(Ar& ar, ::std::size_t& out) {
		LengthType n = 0;
		if (const auto c = dispatchRead<LengthType>(ar, n); c != Errc::Ok) return c;

		if (!::base::fitsIn<::std::size_t>(n)) return Errc::SizeOverflow;

		if constexpr (PREALLOCATE_V<E>) {
			::std::size_t lower_bound = 0;
			if (::base::mulOvf(static_cast<::std::size_t>(n), MIN_SERIALIZED_SIZE_V<E>, lower_bound))
				return Errc::SizeOverflow;
			if (lower_bound > ar.remaining()) return Errc::Truncated;
		} else {
			if (!ar.spendZeroSize(static_cast<::std::size_t>(n))) return Errc::MessageSize;
		}

		out = static_cast<::std::size_t>(n);
		return Errc::Ok;
	}

}  // namespace ser::internal
