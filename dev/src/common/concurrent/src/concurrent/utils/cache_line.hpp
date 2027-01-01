// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file cache_line.hpp
 * @brief Cache line size and padding against false sharing.
 */
#pragma once

#include <base/config/target_info.hpp>
#include <base/types/ints.hpp>

namespace concurrent {
	/**
	 * Cache line size of the target CPU: 128 bytes on Apple Silicon, 64 bytes elsewhere (x86-64).
	 * Data written by different cores is placed on different lines of this size, so a write on
	 * one core does not invalidate the line that another core reads (false sharing).
	 *
	 * @note Not std::hardware_destructive_interference_size: GCC warns that its value depends on
	 * -mtune, so it may differ between translation units built with different flags.
	 */
#if BASE_TARGET_OS_MACOS && BASE_TARGET_ARCH_ARM && BASE_TARGET_ARCH_64
	inline constexpr usize CACHE_LINE_SIZE = 128;
#else
	inline constexpr usize CACHE_LINE_SIZE = 64;
#endif

	/**
	 * Wrapper that gives a value its own cache line.
	 */
	template<typename T>
	struct alignas(CACHE_LINE_SIZE) alignas(T) CacheLinePadded final {
		T value;
	};
}
