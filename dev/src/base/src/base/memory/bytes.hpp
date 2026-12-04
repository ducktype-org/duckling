// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/except/exceptions.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>
#include <type_traits>

/**
 * @file
 * @brief Copying objects and raw bytes in and out of byte buffers, in constant expressions too.
 * @details Every function has two bodies split by `if consteval`. std::memcpy and std::memset
 * are not constexpr, so in a constant expression the bytes go one at a time - an object
 * through std::bit_cast - while at run time they go through memcpy/memset, which the optimizer
 * turns into a single move. Both produce the same bytes.
 *
 * The destination of an object is a FIXED-EXTENT span, `std::span<std::byte, sizeof(T)>`, so
 * a buffer of the wrong size is a compile error rather than an overrun.
 */

namespace base {

	/**
	 * @brief Writes the object representation of @p v into @p dst.
	 * @tparam T a trivially copyable type - its bytes are all there is to it.
	 */
	template<class T>
	constexpr void storeObject(::std::span<::std::byte, sizeof(T)> dst, const T& v) noexcept {
		static_assert(
			::std::is_trivially_copyable_v<T>, "base::storeObject requires a trivially copyable type"
		);
		if consteval {
			const auto arr = ::std::bit_cast<::std::array<::std::byte, sizeof(T)>>(v);
			for (::std::size_t i = 0; i < sizeof(T); ++i) dst[i] = arr[i];
		} else {
			::std::memcpy(dst.data(), &v, sizeof(T));
		}
	}

	/**
	 * @brief Overwrites @p dst with the object representation held in @p src.
	 * @tparam T a trivially copyable, trivially copy-assignable type. A type with const fields
	 * cannot be overwritten in place; it has to be built instead.
	 */
	template<class T>
	constexpr void loadObject(T& dst, ::std::span<const ::std::byte, sizeof(T)> src) noexcept {
		static_assert(
			::std::is_trivially_copyable_v<T>, "base::loadObject requires a trivially copyable type"
		);
		static_assert(
			::std::is_trivially_copy_assignable_v<T>,
			"base::loadObject requires assignability - a type with const fields has to be "
			"constructed, not overwritten"
		);
		if consteval {
			::std::array<::std::byte, sizeof(T)> arr{};
			for (::std::size_t i = 0; i < sizeof(T); ++i) arr[i] = src[i];
			dst = ::std::bit_cast<T>(arr);
		} else {
			::std::memcpy(&dst, src.data(), sizeof(T));
		}
	}

	/**
	 * @brief Copies all of @p src to the front of @p dst.
	 * @pre `dst.size() >= src.size()`.
	 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
	 */
	constexpr void copyBytes(::std::span<::std::byte> dst, ::std::span<const ::std::byte> src) {
		CORE_ASSERT(dst.size() >= src.size(), "base::copyBytes: the destination is too small");
		if consteval {
			for (::std::size_t i = 0; i < src.size(); ++i) dst[i] = src[i];
		} else {
			if (!src.empty()) ::std::memcpy(dst.data(), src.data(), src.size());
		}
	}

	/** @brief Sets every byte of @p dst to @p value. */
	constexpr void fillBytes(::std::span<::std::byte> dst, ::std::byte value) noexcept {
		if consteval {
			for (auto& b: dst) b = value;
		} else {
			if (!dst.empty()) ::std::memset(dst.data(), ::std::to_integer<int>(value), dst.size());
		}
	}

	/**
	 * @brief @p n rounded up to the next multiple of @p alignment.
	 * @pre @p alignment is a power of two, and the result fits in a `std::size_t` - a caller
	 * that cannot rule out an overflow checks `n + (alignment - 1)` itself first.
	 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
	 */
	[[nodiscard]] constexpr ::std::size_t alignUp(::std::size_t n, ::std::size_t alignment) {
		CORE_ASSERT(
			::std::has_single_bit(alignment), "base::alignUp: alignment must be a power of two"
		);
		CORE_ASSERT(
			n <= ::std::numeric_limits<::std::size_t>::max() - (alignment - 1),
			"base::alignUp: the result does not fit in std::size_t"
		);
		return (n + alignment - 1) & ~(alignment - 1);
	}

}  // namespace base
