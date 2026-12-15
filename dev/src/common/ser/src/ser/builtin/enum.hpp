// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <ser/builtin/scalar.hpp>
#include <ser/concepts.hpp>
#include <ser/errc.hpp>

#include <type_traits>
#include <utility>

/**
 * @file
 * @brief Enums in the stream: as their underlying type, scoped and unscoped alike.
 */

namespace ser::builtin {

	/** @brief Any enum, scoped or unscoped (is_enum is true for a cv-qualified one too). */
	template<class T>
	concept EnumLike = ::std::is_enum_v<T>;

	/**
	 * @brief Whether every value of the underlying type is a defined value of the enum.
	 * @details True for a FIXED underlying type - every scoped enum, and an unscoped one
	 * declared `enum E : u32` - and that is exactly when list-initialization from the underlying
	 * type compiles. An unscoped enum without one only has the values of the smallest bit-field
	 * holding its enumerators, and casting anything outside that range to it is undefined
	 * behaviour, which is why such an enum cannot be read.
	 */
	template<class T>
	inline constexpr bool HAS_FIXED_UNDERLYING_TYPE_V
	    = requires { ::std::remove_cv_t<T>{ ::std::underlying_type_t<T>{} }; };

	/** @brief Writes @p v as its underlying type. */
	template<EnumLike T, Writer Ar>
	constexpr Errc writeEnum(Ar& ar, const T& v) {
		using U = ::std::remove_cv_t<T>;
		return writeScalar(ar, ::std::to_underlying(static_cast<U>(v)));
	}

	/**
	 * @brief Reads @p v back as its underlying type.
	 * @details The underlying type is what goes in the stream, so changing it changes the
	 * format - ser::schemaHash is what catches that. No enumerator validation: without
	 * reflection there is no list to check against, and an enum with a fixed underlying type
	 * holding an unlisted value is well-defined.
	 */
	template<EnumLike T, Reader Ar>
	constexpr Errc readEnum(Ar& ar, T& v) {
		using E = ::std::remove_cv_t<T>;
		using U = ::std::underlying_type_t<E>;

		static_assert(
			HAS_FIXED_UNDERLYING_TYPE_V<E>,
			"ser: this is an unscoped enum with no fixed underlying type, so a value off a "
			"corrupt stream that is outside its enumerator range is UNDEFINED BEHAVIOUR "
			"rather than a wrong value - and nothing here can compute that range. Give it a "
			"fixed underlying type - enum E : std::uint32_t { ... } - after which every value "
			"of that type is a defined one, or write a ser::Serializer<E> of your own."
		);

		U raw{};
		if (const auto e = readScalar(ar, raw); e != Errc::Ok) return e;
		v = static_cast<E>(raw);
		return Errc::Ok;
	}

}  // namespace ser::builtin
