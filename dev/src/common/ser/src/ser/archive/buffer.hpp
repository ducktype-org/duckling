// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <ser/concepts.hpp>
#include <ser/config.hpp>
#include <ser/errc.hpp>

#include <cstddef>

/**
 * @file
 * @brief The few things ser::Out asks of its buffer, split by kind: a growable buffer
 * (`ResizableBuffer`, e.g. `std::vector<std::byte>`) and a fixed one (`FixedBuffer`, e.g.
 * `std::span<std::byte>`).
 */

namespace ser::internal {

	/** @brief The first byte of the buffer. */
	template<ByteBuffer B>
	[[nodiscard]] constexpr ::std::byte* bufferData(B& b) noexcept {
		return b.data();
	}

	/** @brief The buffer's size: its content when growable, its capacity when fixed. */
	template<ByteBuffer B>
	[[nodiscard]] constexpr ::std::size_t bufferSize(const B& b) noexcept {
		return b.size();
	}

	/**
	 * @brief Grows the buffer to at least @p need bytes.
	 * @details `need` is the absolute size the buffer must reach, not an increment.
	 */
	template<ResizableBuffer B>
	constexpr Errc bufferEnsure(B& b, ::std::size_t need) {
		if (b.size() < need) b.resize(need);
		return Errc::Ok;
	}

	/** @brief Errc::BufferFull unless the fixed buffer already holds @p need bytes. */
	template<FixedBuffer B>
	constexpr Errc bufferEnsure(const B& b, ::std::size_t need) noexcept {
		return need <= b.size() ? Errc::Ok : Errc::BufferFull;
	}

	/**
	 * @brief Where a fresh ser::Out starts writing.
	 * @details Same split as bufferEnsure, and for the same reason: a growable buffer's size()
	 * is its CONTENT, so a new ser::Out appends after it - which is what ser::append and an
	 * archive driven by hand build one stream out of several writes with. A fixed buffer's
	 * size() is its CAPACITY - there is nothing to append after - so it is filled from the
	 * front. ser::write empties a growable buffer first, so it always starts at 0.
	 */
	template<ResizableBuffer B>
	[[nodiscard]] constexpr ::std::size_t bufferOrigin(const B& b) noexcept {
		return b.size();
	}

	/** @brief A fixed buffer is filled from the front - see the growable overload. */
	template<FixedBuffer B>
	[[nodiscard]] constexpr ::std::size_t bufferOrigin(const B&) noexcept {
		return 0;
	}

	/** @brief Whether writes to this buffer can fail at all. */
	template<class B>
	inline constexpr bool BUFFER_CAN_FAIL = !ResizableBuffer<B>;

}  // namespace ser::internal
