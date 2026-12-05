// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <cstddef>
#include <cstdint>

#if defined(__SANITIZE_ADDRESS__)
	#define SER_HAS_ASAN 1
#elif defined(__has_feature)
	#if __has_feature(address_sanitizer)
		#define SER_HAS_ASAN 1
	#else
		#define SER_HAS_ASAN 0
	#endif
#else
	#define SER_HAS_ASAN 0
#endif

#ifndef SER_DEBUG_POISON
	#ifdef NDEBUG
		#define SER_DEBUG_POISON 0
	#elif SER_HAS_ASAN
		#define SER_DEBUG_POISON 2
	#else
		#define SER_DEBUG_POISON 1
	#endif
#endif

/** @brief Released pool memory is also poisoned for ASan - see ser/debug.hpp. */
#define SER_POISON_WITH_ASAN (SER_DEBUG_POISON >= 2 && SER_HAS_ASAN)

namespace ser {

	struct ConfigGlobal final {
		/**
		 * @brief The version of the serialized format. It goes into every schema hash, so
		 * bumping it makes streams written by an older version unreadable.
		 */
		static constexpr int FORMAT_VERSION = 1;

		/** @brief use u64 as size_type to avoid silent overflows from size_t conversions */
		using SizeType = ::std::uint64_t;

		/** @brief Bounds nesting, so data-dependent recursion cannot overflow the stack. */
		static constexpr ::std::size_t MAX_DEPTH = 256;

		/**
		 * @brief How many elements that may occupy no bytes one archive takes, across all its
		 * containers - see ArchiveBase::spendZeroSize. Over it is Errc::MessageSize, on write
		 * as well as on read.
		 */
		static constexpr ::std::size_t MAX_ZERO_SIZE_ELEMENTS = ::std::size_t{ 1 } << 28;

		// @TODO: #3714 align flat arrays of trivially copyable elements for zero-copy reads
	};

}  // namespace ser
