// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/except/exceptions.hpp>
#include <base/misc/no_unique_address.hpp>

#include <ser/archive/in.hpp>
#include <ser/archive/out.hpp>
#include <ser/concepts.hpp>
#include <ser/config.hpp>
#include <ser/errc.hpp>
#include <ser/internal/dispatch.hpp>
#include <ser/pool/context.hpp>
#include <ser/stream/header.hpp>
#include <ser/stream/options.hpp>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

namespace ser {

	namespace internal {

		/**
		 * @brief The envelope on the throwing path. Every read funnels through readThrowing, and
		 * there a bad header is an exception rather than a code - the code paths get it
		 * back from the catch in ser::read. Reading it also POSITIONS the archive at the
		 * payload, so the caller just carries on.
		 */
		template<class T, class Ctx, class Ar>
		void readEnvelope(Ar& ar, const Options& opt) {
			StreamHeader h{};
			if (const auto e = readHeader(ar, h, opt.user_magic); e != Errc::Ok)
				throwError(e, ar.position());
			if (const auto e = checkHeader<T, Ctx>(h); e != Errc::Ok) throwError(e, ar.position());
		}

	}  // namespace internal

	/**
	 * @brief Owned<T, Ctx>
	 * @details An AGGREGATE on purpose: ser::read builds it as
	 *     Owned<T, Ctx>{ dispatchMake<T>(ar), std::move(ctx) }
	 * where the prvalue initializes `value` directly - no move, and it compiles for types
	 * with const fields.
	 */
	template<class T, class Ctx>
	struct Owned final {
		T                     value;
		NO_UNIQUE_ADDRESS Ctx ctx;

		constexpr T* operator->() noexcept { return &value; }

		constexpr const T* operator->() const noexcept { return &value; }

		constexpr T& operator*() noexcept { return value; }

		constexpr const T& operator*() const noexcept { return value; }

		template<class P>
		constexpr P& pool() {
			return ctx.template pool<P>();
		}

		/**
		 * @brief Taking the object out is safe exactly when dropping the context is safe, which
		 * for now means an empty one. The && forces std::move(r).take(), so the call site
		 * says it consumes.
		 */
		[[nodiscard]] constexpr T take() && noexcept(::std::is_nothrow_move_constructible_v<T>)
			requires(::std::is_empty_v<Ctx>) {
			static_assert(
				::std::move_constructible<T>,
				"ser: owned::take needs a movable T - an object that cannot be moved "
				"cannot be relocated out of the bundle. Build it where it belongs: "
				"ser::In ar{bytes}; T obj{ ser::subMake<F>(ar), ... };"
			);
			return ::std::move(value);
		}
	};

	namespace internal {

		/**
		 * @brief how a panicking entry point stops
		 * @details The panicking forms are for bytes whose validity is an INVARIANT - an object we
		 * are holding on the way out, a buffer we grew ourselves - never for input. Anything off a
		 * disk, out of a socket or from an older build must go through ser::read instead:
		 * CORE_PANIC is std::unreachable() in Release, so a panicking form handed input that
		 * is allowed to be wrong is undefined behaviour there, with no diagnostic.
		 */
		[[noreturn]] inline void panicOnStreamError(const char* what, const Error& e) {
			CORE_PANIC(what, e.message());
		}

		/** @brief the buffer has to be used up */
		template<class Ar>
		void requireFullyConsumed(Ar& ar) {
			if (ar.remaining() != 0) throwError(Errc::TrailingBytes, ar.position());
		}

		/**
		 * @brief the throwing read, which never leaves this namespace
		 * @details An exception is the only way a read can both return the object BY VALUE and
		 * report an error: copy elision is then guaranteed end to end and T never has to be
		 * movable, while a return code has nowhere to sit next to the value.
		 *
		 * It is `internal` because that convention stops at the library's edge - every public
		 * entry point below turns the exception into a ser::Result or a CORE_PANIC, so no
		 * ser::Exception ever escapes into calling code.
		 */
		template<class T, class Ctx>
		[[nodiscard]] Owned<T, Ctx> readThrowing(::std::span<const ::std::byte> bytes, Options opt) {
			static_assert(
				!::std::is_array_v<T>,
				"ser: cannot return a C array by value. Read it in "
				"place: T arr; ser::In{bytes}(arr)."
			);
			Ctx     ctx{};
			In<Ctx> ar{ bytes, ctx };
			if (opt.header) readEnvelope<T, Ctx>(ar, opt);
			// Left-to-right evaluation is guaranteed for braced init, so `ar` is done being
			// used before `ctx` is moved out from under it - and that is also the one place
			// the end-of-buffer check can run: after the object exists, without naming it,
			// which would cost the move this path exists to avoid.
			return Owned<T, Ctx>{ dispatchMake<T>(ar),
			                      (requireFullyConsumed(ar), ::std::move(ctx)) };
		}

		/**
		 * @brief The bare object, with no bundle around it. It drops the context, which is created
		 * here and destroyed on the way out, so anything in the object pointing into it would
		 * dangle before the caller saw it - hence the constraint, an EMPTY context having
		 * nothing to point into.
		 */
		template<class T, class Ctx>
		requires(::std::is_empty_v<Ctx>)
		[[nodiscard]] T readThrowingForce(::std::span<const ::std::byte> bytes, Options opt) {
			static_assert(
				!::std::is_array_v<T>,
				"ser: cannot return a C array by value. Read it "
				"in place: T arr; ser::In{bytes}(arr)."
			);
			Ctx     ctx{};
			In<Ctx> ar{ bytes, ctx };
			if (opt.header) readEnvelope<T, Ctx>(ar, opt);

			if constexpr (::std::move_constructible<T>) {
				T value = dispatchMake<T>(ar);
				requireFullyConsumed(ar);
				return value;
			} else {
				// No local to check after, so the check runs from a destructor - after the
				// object is built in the caller's storage, which a throwing destructor in a
				// return statement destroys again. Skipped while a read error is already
				// unwinding.
				struct ConsumedOnReturn final {
					In<Ctx>& ar;
					int      unwinding = ::std::uncaught_exceptions();

					~ConsumedOnReturn() noexcept(false) {
						if (::std::uncaught_exceptions() == unwinding) requireFullyConsumed(ar);
					}
				} const check{ ar };

				return dispatchMake<T>(ar);
			}
		}

	}  // namespace internal

	// read
	// Two ways to be told a stream is bad, and which one to reach for is a property of
	// where the bytes came from:
	//
	//   read          -> Result<Owned<T, Ctx>>. The stream is INPUT: a file somebody else
	//                    wrote, a cache from an older build, anything that is allowed to
	//                    be wrong. A bad stream is information - log it and carry on
	//                    without whatever it was going to give you.
	//   readOrPanic   -> Owned<T, Ctx>, and CORE_PANIC on a bad stream. The bytes are OURS
	//                    - a blob this program wrote - so reading them back cannot fail
	//                    unless the program is already broken, and there is no state to
	//                    recover to. readOrPanicForce is the same thing returning a bare T.
	//
	// The line between them is not a matter of taste - see internal::panicOnStreamError. Input
	// goes through ser::read. Always.
	//
	// Both return Owned<T, Ctx> rather than a bare T, even when Ctx is empty, so that pools
	// can be added later without touching a call site. readOrPanicForce is the exception,
	// and it says so in its name.
	//
	// All three read the unqualified T: an object is built before it can be const, so
	// read<const X> is read<X>.

	/**
	 * @brief The bundle reaches std::expected through a constructor parameter, and elision never
	 * crosses one - so this path costs exactly one move of Owned<T, Ctx>.
	 */
	template<class T, class Ctx = NoContext>
	[[nodiscard]] Result<Owned<::std::remove_cv_t<T>, Ctx>> read(
		::std::span<const ::std::byte> bytes, Options opt = {}
	) {
		static_assert(
			::std::move_constructible<::std::remove_cv_t<T>>,
			"ser::read: T must be movable, because Result<Owned<T, Ctx>> has to "
			"move the bundle into std::expected. For a type that cannot be moved "
			"use ser::readOrPanic<T>(bytes) - it returns Owned<T, Ctx> by value "
			"and elides everything."
		);
		// std::bad_alloc too: a length the input allows can still ask for more memory than
		// there is, and "no public entry point throws" has to hold for that as well.
		try {
			return internal::readThrowing<::std::remove_cv_t<T>, Ctx>(bytes, opt);
		} catch (const Exception& e) { return fail(e.err()); } catch (const ::std::bad_alloc&) {
			return fail(Errc::OutOfMemory);
		}
	}

	/**
	 * @brief `return f();` where f returns exactly this function's return type is still guaranteed
	 * copy elision inside a try block, so the object is built once, at its final address,
	 * and a T that cannot be moved reads fine here.
	 */
	template<class T, class Ctx = NoContext>
	[[nodiscard]] Owned<::std::remove_cv_t<T>, Ctx> readOrPanic(
		::std::span<const ::std::byte> bytes, Options opt = {}
	) {
		try {
			return internal::readThrowing<::std::remove_cv_t<T>, Ctx>(bytes, opt);
		} catch (const Exception& e) {
			internal::panicOnStreamError("failed to deserialize: ", e.err());
		}
	}

	/**
	 * @brief The bare object:
	 *
	 *     const Config cfg = ser::readOrPanicForce<Config>(bytes);
	 *
	 * A stateful context means readOrPanic instead, and the object stays bundled with the
	 * pools it may point into - see the note on internal::readThrowingForce.
	 */
	template<class T, class Ctx = NoContext>
	requires(::std::is_empty_v<Ctx>) [[nodiscard]] ::std::remove_cv_t<T> readOrPanicForce(
		::std::span<const ::std::byte> bytes, Options opt = {}
	) {
		try {
			return internal::readThrowingForce<::std::remove_cv_t<T>, Ctx>(bytes, opt);
		} catch (const Exception& e) {
			internal::panicOnStreamError("failed to deserialize: ", e.err());
		}
	}

	namespace internal {

		/**
		 * @brief One message, written wherever a fresh ser::Out starts - see bufferOrigin.
		 * @details A failure leaves a growable buffer exactly as it was found: whatever this call
		 * had already written is cut off again, so a buffer holding earlier messages never ends
		 * in half of a new one.
		 */
		template<ByteBuffer Buf, class T>
		[[nodiscard]] Result<> writeMessage(Buf& buf, const T& x, const Options& opt) {
			Out<Buf>            ar{ buf };
			const ::std::size_t start = ar.position();

			const auto r = [&]() -> Result<> {
				// Written twice, and that is what payload_size costs: the size is not known until
				// the payload is out, so the first copy reserves the 32 bytes and the second -
				// after finish(), so pool data counts as payload - patches them.
				StreamHeader h{};
				if (opt.header) {
					h = StreamHeader::forType<T>(opt.user_magic);
					if (const auto e = writeHeader(ar, h); e != Errc::Ok)
						return fail(e, ar.position());
				}
				const ::std::size_t payload_start = ar.position();

				if (const auto e = ar(x); e != Errc::Ok) return fail(e, ar.position());
				if (const auto e = ar.finish(); e != Errc::Ok) return fail(e, ar.position());

				if (opt.header) {
					const ::std::size_t end = ar.position();
					h.payload_size          = static_cast<::std::uint64_t>(end - payload_start);
					ar.setPosition(start);
					if (const auto e = writeHeader(ar, h); e != Errc::Ok)
						return fail(e, ar.position());
					ar.setPosition(end);
				}
				return ok();
			}();

			if constexpr (ResizableBuffer<Buf>)
				if (!r) buf.resize(start);
			return r;
		}

	}  // namespace internal

	/**
	 * @brief Writes @p x as one message, REPLACING whatever a growable buffer held.
	 * @details A `std::vector<std::byte>` is emptied first - its capacity stays, so reusing one
	 * buffer for message after message allocates only when a message outgrows it. A fixed
	 * buffer (`std::span<std::byte>`) is filled from the front. To put several messages into
	 * one growable buffer, use ser::append instead.
	 *
	 * On failure a growable buffer is left empty, a fixed one partially overwritten.
	 */
	template<ByteBuffer Buf, class T>
	[[nodiscard]] Result<> write(Buf& buf, const T& x, Options opt = {}) {
		if constexpr (ResizableBuffer<Buf>) buf.resize(0);
		return internal::writeMessage(buf, x, opt);
	}

	/**
	 * @brief Writes @p x as one message AFTER whatever a growable buffer already holds.
	 * @details Each call starts where the last one stopped, so several objects written
	 * separately end up as one stream. A fixed buffer has nothing to append to - a span's
	 * size() is capacity - so there it is the same as ser::write.
	 *
	 *     ser::write(buf, header);         // buf: [header]
	 *     ser::append(buf, payload);       // buf: [header][payload]
	 *
	 * Reading them back is one ARCHIVE rather than two calls to ser::read, because ser::read
	 * always starts at the front of the span it is given and never says how far it got. An
	 * archive does say: ar.position() is public, and so are ar.size(), ar.remaining() and
	 * ar.setPosition(p).
	 *
	 *     ser::In ar{bytes};
	 *     if (const auto e = ar(header); e != Errc::Ok) return {e, ar.position()};
	 *     if (const auto e = ar(payload); e != Errc::Ok) return {e, ar.position()};
	 *     const usize consumed = ar.position();   // where the next message begins
	 *
	 * One append is one call to finish(), which is what flushes that message's pools - so
	 * appending several messages means several self-contained messages, not one message in
	 * several pieces. A failed append cuts the buffer back to where it started.
	 */
	template<ByteBuffer Buf, class T>
	[[nodiscard]] Result<> append(Buf& buf, const T& x, Options opt = {}) {
		return internal::writeMessage(buf, x, opt);
	}

	/**
	 * @brief Read can legitimately fail because its input is somebody else's bytes,
	 * while a write is handed an object the caller is already holding
	 */
	template<ByteBuffer Buf, class T>
	void writeOrPanic(Buf& buf, const T& x, Options opt = {}) {
		if (const auto r = write(buf, x, opt); !r)
			internal::panicOnStreamError("failed to serialize: ", r.error());
	}

	/** @brief ser::append for an object we are already holding - see writeOrPanic. */
	template<ByteBuffer Buf, class T>
	void appendOrPanic(Buf& buf, const T& x, Options opt = {}) {
		if (const auto r = append(buf, x, opt); !r)
			internal::panicOnStreamError("failed to serialize: ", r.error());
	}

}  // namespace ser
