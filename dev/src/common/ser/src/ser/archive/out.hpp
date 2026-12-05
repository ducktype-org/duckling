// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/comptime/type_list.hpp>
#include <base/comptime/type_traits.hpp>
#include <base/except/exceptions.hpp>
#include <base/memory/bytes.hpp>
#include <base/numeric/overflow.hpp>

#include <ser/archive/archive_base.hpp>
#include <ser/archive/buffer.hpp>
#include <ser/archive/fwd.hpp>
#include <ser/concepts.hpp>
#include <ser/config.hpp>
#include <ser/errc.hpp>
#include <ser/internal/dispatch_fwd.hpp>
#include <ser/pool/context.hpp>

#include <bit>
#include <cstddef>
#include <span>
#include <tuple>
#include <type_traits>

namespace ser {

	/**
	 * @brief Writes values into a byte buffer - the writing half of an archive.
	 * @details position(), depth()/pushDepth()/popDepth(), pool<P>() and the context storage
	 * come from ArchiveBase - see the note there on why they are shared.
	 * @tparam Buf the buffer: anything with `data() -> std::byte*` and `size()`. A growable one
	 * (`std::vector<std::byte>`) is APPENDED to and resized as needed; a fixed one
	 * (`std::span<std::byte>`) is filled from the front and a write past its end fails with
	 * Errc::BufferFull. It is checked with a static_assert rather than a constraint on
	 * purpose: an Out is built through CTAD, and there a failed constraint only says "no
	 * viable deduction guide", while the assert names the requirement.
	 * @tparam Ctx the context; leave it at ser::NoContext until pools exist.
	 */
	template<class Buf, class Ctx>
	class Out final: public internal::ArchiveBase<Ctx> {
		static_assert(
			ByteBuffer<Buf>,
			"ser::Out: Buf must expose data() -> std::byte* and size(). "
			"Use std::vector<std::byte> (growable) or std::span<std::byte> (fixed)."
		);

		using Base = internal::ArchiveBase<Ctx>;
		using Base::context;
		using Base::pos;  // the base is dependent, so pos is not found unqualified

		Buf& buf;

	public:
		static constexpr bool IS_WRITING = true;
		using BufferType                 = Buf;
		using ContextType                = Ctx;

		/**
		 * @brief Writes into @p b, with an empty context.
		 * @details A growable buffer is APPENDED to - a fresh archive begins at b.size() - while a
		 * fixed buffer is filled from the front, its size() being capacity and carrying no
		 * notion of how much is already written. To continue inside a fixed one, keep the
		 * archive and keep calling it.
		 */
		constexpr explicit Out(Buf& b) noexcept requires(::std::is_empty_v<Ctx>): buf(b) {
			pos = internal::bufferOrigin(b);
		}

		/** @brief Writes into @p b, with a context the caller keeps alive - see Out(Buf&). */
		constexpr Out(Buf& b, Ctx& c) noexcept: Base(c), buf(b) { pos = internal::bufferOrigin(b); }

		/**
		 * @brief Serialization entry point: writes each argument in order.
		 * @details Stops at the first failure; the returned code belongs to that argument.
		 */
		template<class... Ts>
		constexpr Errc operator()(const Ts&... xs) {
			Errc e        = Errc::Ok;
			::std::ignore = (((e = internal::dispatchWrite<Ts>(*this, xs)) == Errc::Ok) && ...);
			return e;
		}

		/**
		 * @brief Writes the object representation of @p v.
		 * @details One copy straight into the buffer - see base::storeObject. Not the same name
		 * as writeBytes on purpose: as overloads, a non-const span or vector would pick this
		 * template as the exact match and write the span object itself instead of its bytes.
		 * @return Errc::BufferFull or Errc::SizeOverflow when the bytes do not fit - see reserve().
		 */
		template<class T>
		constexpr Errc writeRaw(const T& v) {
			if (const auto e = reserve(sizeof(T)); e != Errc::Ok) return e;
			::base::storeObject(claim<sizeof(T)>(), v);
			return Errc::Ok;
		}

		/**
		 * @brief Writes the bytes of @p src, as they are.
		 * @return Errc::BufferFull or Errc::SizeOverflow when they do not fit - see reserve().
		 */
		constexpr Errc writeBytes(::std::span<const ::std::byte> src) {
			if (const auto e = reserve(src.size()); e != Errc::Ok) return e;
			::base::copyBytes(claim(src.size()), src);
			return Errc::Ok;
		}

		/**
		 * @brief Makes room for @p n more bytes after the current position.
		 * @details `n` is an increment on top of the current position, not an absolute size. A
		 * growable buffer is resized; a fixed one only checked.
		 * @return Errc::SizeOverflow when position() + n overflows, Errc::BufferFull when a fixed
		 * buffer is too small.
		 */
		constexpr Errc reserve(::std::size_t n) {
			::std::size_t need = 0;
			if (::base::addOvf(pos, n, need)) return Errc::SizeOverflow;
			return internal::bufferEnsure(buf, need);
		}

		/**
		 * @brief Writes zero bytes until position() is a multiple of @p align.
		 * @pre @p align is a power of two.
		 * @return Errc::SizeOverflow when the aligned position overflows, Errc::BufferFull when a
		 * fixed buffer is too small.
		 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
		 */
		constexpr Errc padTo(::std::size_t align) {
			CORE_ASSERT(
				::std::has_single_bit(align), "ser::Out::padTo: alignment must be a power of two"
			);
			// alignUp needs pos + (align - 1) to fit; ceiling is only that check's output
			[[maybe_unused]] ::std::size_t ceiling = 0;
			if (::base::addOvf(pos, align - 1, ceiling)) return Errc::SizeOverflow;
			const ::std::size_t n = ::base::alignUp(pos, align) - pos;
			if (n == 0) return Errc::Ok;
			if (const auto e = reserve(n); e != Errc::Ok) return e;
			::base::fillBytes(claim(n), ::std::byte{ 0 });
			return Errc::Ok;
		}

		/**
		 * @brief Moves the write position to @p p, an offset into the buffer.
		 * @details Rewinding is how the header gets patched once the payload size is known. The
		 * bound is the buffer, which is why it is not shared with ser::In.
		 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
		 */
		constexpr void setPosition(::std::size_t p) {
			CORE_ASSERT(
				p <= internal::bufferSize(buf),
				"ser::Out::setPosition: position past the end of the buffer"
			);
			pos = p;
		}

		/**
		 * @brief Completes the message: writes whatever the context collected while it was
		 * written.
		 * @details Call it exactly once per message, after the last `ar(...)` and before the bytes
		 * are used. ser::write and ser::append call it themselves; only code that drives an
		 * Out by hand has to.
		 *
		 * Today it does nothing - no pool exists yet, and with ser::NoContext it folds away.
		 * Once pools land, this is what appends the message's pool data after the payload:
		 * skip it, and the stream holds pool indices with no pool behind them, which fails to
		 * read back.
		 */
		constexpr Errc finish() { return context().finish(); }

	private:
		/**
		 * @brief Hands out the next @p n bytes of the buffer and moves past them.
		 * @pre reserve(n) == Errc::Ok.
		 */
		[[nodiscard]] constexpr ::std::span<::std::byte> claim(::std::size_t n) {
			CORE_ASSERT(
				n <= internal::bufferSize(buf) - pos,
				"ser::Out::claim: called without a successful reserve()"
			);
			const ::std::span<::std::byte> chunk{ internal::bufferData(buf) + pos, n };
			pos += n;
			return chunk;
		}

		/** @brief claim(n) with the size in the type. */
		template<::std::size_t N>
		[[nodiscard]] constexpr ::std::span<::std::byte, N> claim() {
			return claim(N).template first<N>();
		}
	};

}  // namespace ser
