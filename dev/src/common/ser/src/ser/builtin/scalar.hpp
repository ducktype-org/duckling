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
#include <type_traits>

namespace ser::builtin {

	template<class T>
	concept ScalarLike = ::std::is_arithmetic_v<::std::remove_cv_t<T>>
	                  || ::std::is_same_v<::std::remove_cv_t<T>, ::std::byte>;

	/**
	 * @brief long double is not a serializable type.
	 * @details On x86-64 it is the x87 80-bit format in 16 bytes, so 6 of them are padding and
	 * equal values would not give equal streams. Elsewhere it has no padding (it is `double` on
	 * arm64 Apple and MSVC, binary128 on aarch64 Linux), but it is refused there too: allowing
	 * it per platform would also mean putting its FORMAT into the schema hash, or a stream of
	 * x87 values and one of binary128 values - same size, same header flags - would be read
	 * as one another without a word.
	 */
	template<class T>
	inline constexpr bool SCALAR_IS_SERIALIZABLE_V
	    = !::std::is_same_v<::std::remove_cv_t<T>, long double>;

#define SER_INTERNAL_ASSERT_SCALAR_SERIALIZABLE(T)                                           \
	static_assert(                                                                           \
		SCALAR_IS_SERIALIZABLE_V<T>,                                                         \
		"ser: long double has padding bytes on this platform, so equal values would not "    \
		"produce equal streams. Use double, or write the significant bytes yourself with a " \
		"Serializer<T>."                                                                     \
	);                                                                                       \
	static_assert(                                                                           \
		!::std::is_integral_v<T> || ::std::is_same_v<T, bool>                                \
	        || ::std::has_unique_object_representations_v<T>,                                \
		"ser: this integer type has padding bits on this platform, so its bytes are not "    \
		"its value."                                                                         \
	);

	/**
	 * @brief bool is not "just one byte"
	 * @details sizeof(bool) is implementation-defined, and a bool holding anything other than 0 or 1
	 * is undefined behaviour - memcpy from a corrupted stream would poison every later branch
	 * on it. So bool goes in the stream as an explicit 0/1 byte and comes back validated.
	 */

	template<ScalarLike T, Writer Ar>
	constexpr Errc writeScalar(Ar& ar, const T& v) {
		using U = ::std::remove_cv_t<T>;
		SER_INTERNAL_ASSERT_SCALAR_SERIALIZABLE(U)
		if constexpr (::std::is_same_v<U, bool>)
			return ar.writeRaw(static_cast<::std::byte>(v ? 1 : 0));
		else
			return ar.writeRaw(v);
	}

	template<ScalarLike T, Reader Ar>
	constexpr Errc readScalar(Ar& ar, T& v) {
		using U = ::std::remove_cv_t<T>;
		SER_INTERNAL_ASSERT_SCALAR_SERIALIZABLE(U)
		if constexpr (::std::is_same_v<U, bool>) {
			::std::byte b{};
			if (const auto e = ar.readRaw(b); e != Errc::Ok) return e;
			if (b != ::std::byte{ 0 } && b != ::std::byte{ 1 }) return Errc::InvalidValue;
			v = (b == ::std::byte{ 1 });
			return Errc::Ok;
		} else {
			return ar.readRaw(v);
		}
	}

	template<class T>
	inline constexpr ::std::size_t SCALAR_SERIALIZED_SIZE
	    = ::std::is_same_v<::std::remove_cv_t<T>, bool> ? ::std::size_t{ 1 } : sizeof(T);

}  // namespace ser::builtin
