// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file hash_mix.hpp
 * @brief Cheap bit mixers for in-memory hash values.
 */
#pragma once

#include <base/types/ints.hpp>

namespace base {
	/** 2^64 / golden ratio, odd: multiplying by it spreads consecutive integers far apart. */
	inline constexpr u64 HASH_GOLDEN_RATIO_64 = 0x9e'37'79'b9'7f'4a'7c'15ULL;

	/**
	 * @brief Mixes all bits of @p x into all bits of the result (murmur3 fmix64 finalizer).
	 *
	 * Use it to turn structured values (sequential ids, pointers, XOR-combined words) into
	 * well distributed hash values. It is a bijection, so distinct inputs never collide.
	 *
	 * @note In-memory hashing only: the result must never be persisted.
	 */
	[[nodiscard]]
	constexpr u64 hashMix64(u64 x) noexcept {
		x ^= x >> 33;
		x *= 0xff'51'af'd7'ed'55'8c'cdULL;
		x ^= x >> 33;
		x *= 0xc4'ce'b9'fe'1a'85'ec'53ULL;
		x ^= x >> 33;
		return x;
	}

	/**
	 * @brief Combines an already mixed @p seed with another value @p value.
	 * Order dependent, so (a, b) and (b, a) give different results.
	 */
	[[nodiscard]]
	constexpr u64 hashCombine64(u64 seed, u64 value) noexcept {
		return hashMix64(seed ^ (value + HASH_GOLDEN_RATIO_64 + (seed << 6) + (seed >> 2)));
	}
}
