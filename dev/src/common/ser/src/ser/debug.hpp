// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <ser/config.hpp>

#include <cstddef>
#include <cstring>

#if SER_POISON_WITH_ASAN
	#include <sanitizer/asan_interface.h>
#endif

// @TODO: #3716 poison released pool slots once the Box/Ref pool exists, nothing calls these yet
namespace ser::internal {

	/**
	 * @brief What released pool memory is overwritten with.
	 * @details 0xCD is the conventional debug fill byte (MSVC's debug heap uses it, and so do many
	 * poisoning schemes), so a slot read after it was released stands out in a debugger rather
	 * than looking like plausible data. ASan never looks at byte patterns - it tracks poisoned
	 * REGIONS instead - which is why SER_POISON_WITH_ASAN poisons the region on top of writing
	 * the pattern.
	 */
	inline constexpr ::std::byte POISON_BYTE{ 0xCD };

	/** @brief Marks @p n bytes at @p p as released - see POISON_BYTE and SER_DEBUG_POISON. */
	inline void poison([[maybe_unused]] void* p, [[maybe_unused]] ::std::size_t n) noexcept {
#if SER_DEBUG_POISON >= 1
		::std::memset(p, ::std::to_integer<int>(POISON_BYTE), n);
	#if SER_POISON_WITH_ASAN
		__asan_poison_memory_region(p, n);
	#endif
#endif
	}

	/** @brief Undoes poison() before the memory is handed out again. */
	inline void unpoison([[maybe_unused]] void* p, [[maybe_unused]] ::std::size_t n) noexcept {
#if SER_POISON_WITH_ASAN
		__asan_unpoison_memory_region(p, n);
#endif
	}

}  // namespace ser::internal
