// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

/**
 * @file
 * @brief MIN_SERIALIZED_SIZE_V<T>
 * @details A lower bound on the number of bytes a serialized T takes. Reading a container with
 * length n, ser rejects the length when fewer than n * MIN_SERIALIZED_SIZE_V<E> bytes are left, so
 * a corrupt length cannot trigger a huge allocation.
 *
 * Where it comes from, in order:
 *   - a `ser::MinSerializedSize<T>` specialization - how a `Serializer<T>` declares it;
 *   - `ser_serialize_as`: the size of the type it names;
 *   - a type with hooks (see internal/classify.hpp): `static constexpr std::size_t
 *     SER_MIN_SIZE = N;` in the class, or the described fields for SER_DESCRIBE and
 *     SER_DESCRIBE_MAKE, which know them. A hand-written hook that declares nothing is a
 *     compile error: nothing can know what it writes, and a silent 0 would bound a container
 *     of it by ConfigGlobal::MAX_ZERO_SIZE_ELEMENTS instead of by the input. A hook that can
 *     really write nothing declares 0, and says so;
 *   - scalars, enums, empty types and walked fields measure themselves.
 * In Dev builds dispatch checks that a hook really wrote at least what its type declares.
 */

#include <base/comptime/type_list.hpp>
#include <base/comptime/type_traits.hpp>

#include <ser/builtin/enum.hpp>
#include <ser/builtin/scalar.hpp>
#include <ser/config.hpp>
#include <ser/internal/access_detect.hpp>
#include <ser/internal/classify.hpp>
#include <ser/internal/describe.hpp>
#include <ser/pool/context.hpp>

#include <cstddef>
#include <type_traits>

namespace ser {

	template<class T>
	struct MinSerializedSize;

	template<class T>
	inline constexpr ::std::size_t MIN_SERIALIZED_SIZE_V
		= MinSerializedSize<::std::remove_cv_t<T>>::VALUE;

	/**
	 * @internal How `MinSerializedSize` is computed. Kept in this header because the public half
	 * is a single trait over it: a separate file would leave an eight-line public header that
	 * says nothing on its own.
	 */
	namespace internal {

		template<class... Fs>
		[[nodiscard]] consteval ::std::size_t sumMinSerializedSize(::base::TypeList<Fs...>) {
			return (::std::size_t{ 0 } + ... + MIN_SERIALIZED_SIZE_V<Fs>);
		}

		/** @brief For a type whose hooks own its format - see the file comment. */
		template<class T>
		[[nodiscard]] consteval ::std::size_t hookMinSerializedSize() {
			if constexpr (Access::HAS_MIN_SIZE_V<T>) return Access::declaredMinSize<T>();
			// The described fields are the format only when the in-class hooks own the type -
			// the same rule as the schema hash.
			else if constexpr (Access::HAS_DESCRIBED_V<T>
			                   && HOOK_OWNER_V<T, CanonicalWriter<NoContext>> == HookLevel::Member)
				return sumMinSerializedSize(DescribedTypesT<T>{});
			else {
				static_assert(
					::base::DEPENDENT_FALSE_V<T>,
					"ser: this type's hooks own its format, so nothing can work out the least "
					"number of bytes it writes - declare it: `static constexpr std::size_t "
					"SER_MIN_SIZE = N;` in the class, or - for a type you cannot edit, or one "
					"with a ser::Serializer<T> - a ser::MinSerializedSize<T> specialization. 0 "
					"is allowed for a hook that can write nothing."
				);
				return 0;
			}
		}

		template<class T>
		[[nodiscard]] consteval ::std::size_t computeMinSerializedSize() {
			if constexpr (Access::HAS_SERIALIZE_AS_V<T>)
				return MIN_SERIALIZED_SIZE_V<::std::remove_cv_t<Access::SerializeAsT<T>>>;
			// The hooks come before every builtin rule, as they do in dispatch: whatever owns
			// the format is what knows how small it can be.
			else if constexpr (HAS_HOOK_OWNER_V<T, CanonicalWriter<NoContext>>)
				return hookMinSerializedSize<T>();
			// bool is one byte in the stream whatever sizeof(bool) is on this platform:
			// the object representation never reaches the stream.
			else if constexpr (::std::is_same_v<T, bool>)
				return 1;
			else if constexpr (builtin::ScalarLike<T> || builtin::EnumLike<T>)
				return sizeof(T);
			else if constexpr (::std::is_empty_v<T>)
				return 0;  // truthful: an empty type writes nothing
			else if constexpr (CAN_ENUMERATE_MEMBERS_V<T>)
				return sumMinSerializedSize(FieldTypesT<T>{});
			else
				return 1;  // nothing serializes it; dispatch says so
		}

	}  // namespace internal

	template<class T>
	struct MinSerializedSize {
		static constexpr ::std::size_t VALUE = internal::computeMinSerializedSize<T>();
	};

}  // namespace ser
