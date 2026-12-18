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

#include <base/types/ints.hpp>

namespace concurrent {
	/**
	 * Cache line size of x86-64 CPUs. Data written by different cores is placed on different
	 * lines of this size, so a write on one core does not invalidate the line that another core
	 * reads (false sharing).
	 *
	 * @note Not std::hardware_destructive_interference_size: GCC warns that its value depends on
	 * -mtune, so it may differ between translation units built with different flags.
	 */
	inline constexpr usize CACHE_LINE_SIZE = 64;

	/**
	 * Wrapper that gives a value its own cache line.
	 */
	template<typename T>
	struct alignas(CACHE_LINE_SIZE)  alignas(T) CacheLinePadded final {
		T value;
	};
}
