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

#include <ser/archive/archive_base.hpp>
#include <ser/archive/fwd.hpp>
#include <ser/concepts.hpp>
#include <ser/config.hpp>
#include <ser/errc.hpp>
#include <ser/internal/dispatch_fwd.hpp>
#include <ser/pool/context.hpp>

#include <cstddef>
#include <span>
#include <tuple>
#include <type_traits>

namespace ser {

	/**
	 * @brief Reads values back from a span of bytes - the reading half of an archive.
	 * @details Shares position(), the depth counter, pool<P>() and the context storage with
	 * ser::Out through ArchiveBase - see the note there on why they are shared.
	 * @tparam Ctx the context; leave it at ser::NoContext until pools exist.
	 */
	template<class Ctx>
	class In final: public internal::ArchiveBase<Ctx> {
		using Base = internal::ArchiveBase<Ctx>;
		using Base::pos;  // the base is dependent, so pos is not found unqualified

		::std::span<const ::std::byte> bytes;

	public:
		static constexpr bool IS_READING = true;
		using ContextType                = Ctx;

		/** @brief Reads @p b from its first byte, with an empty context. */
		constexpr explicit In(::std::span<const ::std::byte> b) noexcept
			requires(::std::is_empty_v<Ctx>)
			  : bytes(b) {}

		/** @brief Reads @p b from its first byte, with a context the caller keeps alive. */
		constexpr In(::std::span<const ::std::byte> b, Ctx& c) noexcept: Base(c), bytes(b) {}

		/**
		 * @brief Deserialization entry point: reads each argument in order.
		 * @details Stops at the first failure; the returned code belongs to that argument. The
		 * requires clause turns "you passed a const object" into one readable line instead of
		 * a wall of template errors deep inside dispatch.
		 */
		template<class... Ts>
		requires(!::std::is_const_v<Ts> && ...) constexpr Errc operator()(Ts&... xs) {
			Errc e        = Errc::Ok;
			::std::ignore = (((e = internal::dispatchRead<Ts>(*this, xs)) == Errc::Ok) && ...);
			return e;
		}

		/**
		 * @brief Overwrites @p dst with the object representation of the next sizeof(T) bytes.
		 * @details One copy straight into the destination - see base::loadObject.
		 * @return Errc::Truncated when fewer than sizeof(T) bytes are left.
		 */
		template<class T>
		constexpr Errc readRaw(T& dst) {
			if (const auto e = ensure(sizeof(T)); e != Errc::Ok) return e;
			::base::loadObject(dst, take<sizeof(T)>());
			return Errc::Ok;
		}

		/**
		 * @brief Fills all of @p dst with the next dst.size() bytes, as they are.
		 * @return Errc::Truncated when fewer bytes are left.
		 */
		constexpr Errc readBytes(::std::span<::std::byte> dst) {
			if (const auto e = ensure(dst.size()); e != Errc::Ok) return e;
			::base::copyBytes(dst, take(dst.size()));
			return Errc::Ok;
		}

		/** @brief Bytes left to read: size() - position(). */
		[[nodiscard]] constexpr ::std::size_t remaining() const noexcept {
			return bytes.size() - pos;
		}

		/** @brief Errc::Ok when at least @p n bytes are left to read, Errc::Truncated otherwise. */
		constexpr Errc ensure(::std::size_t n) const noexcept {
			return n <= remaining() ? Errc::Ok : Errc::Truncated;
		}

		/**
		 * @brief Consumes the next @p n bytes and returns a view of them.
		 * @pre ensure(n) == Errc::Ok - checked in a Dev build, assumed in Release.
		 * @details Kept apart from ensure() so the bounds check can be hoisted out of a loop once,
		 * instead of paid per element.
		 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
		 */
		[[nodiscard]] constexpr ::std::span<const ::std::byte> take(::std::size_t n) {
			CORE_ASSERT(n <= remaining(), "ser::In::take: called without a successful ensure()");
			const auto chunk = bytes.subspan(pos, n);
			pos += n;
			return chunk;
		}

		/**
		 * @brief take(n) with the size in the type, for a destination that wants exactly N bytes.
		 * @pre ensure(N) == Errc::Ok.
		 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
		 */
		template<::std::size_t N>
		[[nodiscard]] constexpr ::std::span<const ::std::byte, N> take() {
			return take(N).template first<N>();
		}

		/** @brief Size of the whole input in bytes - not what is left; that is remaining(). */
		[[nodiscard]] constexpr ::std::size_t size() const noexcept { return bytes.size(); }

		/**
		 * @brief Moves the read position to @p p, an offset from the start of the input.
		 * @note Not noexcept: CORE_ASSERT throws base::Panic in a Dev build.
		 */
		constexpr void setPosition(::std::size_t p) {
			CORE_ASSERT(
				p <= bytes.size(), "ser::In::setPosition: position past the end of the stream"
			);
			pos = p;
		}
	};

}  // namespace ser
