// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

/**
 * @file
 * @brief base::Map, base::VectorMap, base::HashMap
 * @details Three shapes, three reasons.
 *
 *   MapWrapper<C>     base::Map is this over std::map. It IS its container - public
 *                     inheritance, no data of its own - so the adapter casts to the base and
 *                     hands the work to the std adapter. Same bytes, same schema: a base::Map
 *                     stream reads into a std::map and back.
 *   VectorMap         a vector of Optional slots indexed by the key, so the key is never
 *                     in the stream. Written densely, so empty slots at the end survive the
 *                     round-trip - but not canonically: erase() resets a slot without
 *                     shrinking the vector, so a map that once held key 5 writes six slots
 *                     where an equal map built without it writes one.
 *   HashMap           length prefix, then each key followed by its value - the same format
 *                     as std::map, so the same schema, and a stream really does move
 *                     between them. The bucket layout is rebuilt on read, which is what
 *                     makes that true.
 *
 * The cast in MapWrapper's adapter is the point of it: the wrapper hides operator[] and
 * insert to force put(), and the cast puts the std API back in scope. Nothing is bypassed -
 * the wrapper has no invariant of its own.
 */

#include <base/collections/hashmap.hpp>
#include <base/collections/maps.hpp>

#include <ser/base/optional.hpp>
#include <ser/concepts.hpp>
#include <ser/errc.hpp>
#include <ser/hash.hpp>
#include <ser/internal/container.hpp>
#include <ser/internal/dispatch_fwd.hpp>
#include <ser/internal/fillable.hpp>
#include <ser/serializer.hpp>
#include <ser/std/map.hpp>
#include <ser/std/vector.hpp>
#include <ser/traits.hpp>

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

namespace ser {

	/** @brief MapWrapper: base::Map */

	template<class ContainerType>
	struct MinSerializedSize<::base::MapWrapper<ContainerType>> {
		static constexpr ::std::size_t VALUE = MinSerializedSize<ContainerType>::VALUE;
	};

	/**
	 * @brief Delegated rather than mixed here, because the wrapper adds nothing to the format.
	 * Without this it would hash as an opaque hook - sizeof and alignof only - and
	 * sizeof(std::map) does not depend on K or V, so every base::Map in the program would
	 * share one schema.
	 */
	template<class ContainerType>
	struct Schema<::base::MapWrapper<ContainerType>> {
		template<class Mode, class Seen>
		static consteval ::std::uint64_t mix(::std::uint64_t h) {
			return internal::schemaOf<ContainerType, Mode, Seen>(h);
		}
	};

	template<class ContainerType>
	struct Serializer<::base::MapWrapper<ContainerType>> {
		/**
		 * @brief Self is a named template parameter rather than `auto&` so that is_const_v answers
		 * about the OBJECT - decltype(self) would be a reference, and a reference is never
		 * const on top.
		 */
		template<class Ar, class Self>
		static constexpr Errc visit(Ar& ar, Self& self) {
			using Base
			    = ::std::conditional_t<::std::is_const_v<Self>, const ContainerType, ContainerType>;
			return ar(static_cast<Base&>(self));
		}
	};

	/** @brief VectorMap */

	template<class KEY_T, class DATA_T, bool is_move, bool is_copy>
	struct MinSerializedSize<::base::VectorMap<KEY_T, DATA_T, is_move, is_copy>> {
		static constexpr ::std::size_t VALUE
		    = MinSerializedSize<::std::vector<::base::Optional<DATA_T>>>::VALUE;
	};

	template<class KEY_T, class DATA_T, bool is_move, bool is_copy>
	struct Schema<::base::VectorMap<KEY_T, DATA_T, is_move, is_copy>> {
		template<class Mode, class Seen>
		static consteval ::std::uint64_t mix(::std::uint64_t h) {
			// The key is not in the stream - it is the index - but it is in the hash on
			// purpose: two VectorMaps keyed by different strong id types produce
			// byte-identical streams, and without this the envelope could not tell them
			// apart. is_move and is_copy are left out for the mirror-image reason: they
			// change what the type lets you do, not what it writes.
			h = internal::schemaText(h, "base.VectorMap");
			h = internal::schemaOf<KEY_T, Mode, Seen>(h);
			return internal::schemaOf<DATA_T, Mode, Seen>(h);
		}
	};

	template<class KEY_T, class DATA_T, bool is_move, bool is_copy>
	struct Serializer<::base::VectorMap<KEY_T, DATA_T, is_move, is_copy>> {
		using Vm = ::base::VectorMap<KEY_T, DATA_T, is_move, is_copy>;

		/**
		 * @brief Asymmetric, and that is why this is not a visit: element_count is a function of
		 * the slot vector, so it is recomputed on read rather than read from the stream. Writing it
		 * would let a corrupt stream disagree with the vector, and then size() and empty() both
		 * lie.
		 */
		static constexpr Errc write(Writer auto& ar, const Vm& m) { return ar(m.map); }

		/**
		 * @details A read that fails - or throws - halfway leaves the map EMPTY, not with the
		 * slots that were already filled: element_count could not describe those, and a later
		 * erase would underflow it.
		 */
		static constexpr Errc read(Reader auto& ar, Vm& m) {
			// Runs on every way out, an exception included; only a finished read keeps the slots.
			struct EmptyUnlessDone final {
				Vm&  m;
				bool done = false;

				constexpr ~EmptyUnlessDone() {
					if (!done) {
						m.map.clear();
						m.element_count = 0;
					}
				}
			} guard{ m };

			m.element_count = 0;
			if (const auto c = ar(m.map); c != Errc::Ok) return c;

			for (const auto& slot: m.map)
				if (slot.has_value()) ++m.element_count;
			guard.done = true;
			return Errc::Ok;
		}
	};

	/** @brief HashMap */

	template<class KEY_T, class DATA_T, class HASH_T, ::u64 BLOCK>
	struct MinSerializedSize<::base::HashMap<KEY_T, DATA_T, HASH_T, BLOCK>> {
		static constexpr ::std::size_t VALUE = sizeof(internal::LengthType);
	};

	/**
	 * @brief The same hash as std::map and std::unordered_map, because it is the same format. The
	 * hash functor and the allocator block size are not in the stream and are not hashed.
	 */
	template<class KEY_T, class DATA_T, class HASH_T, ::u64 BLOCK>
	struct Schema<::base::HashMap<KEY_T, DATA_T, HASH_T, BLOCK>> {
		template<class Mode, class Seen>
		static consteval ::std::uint64_t mix(::std::uint64_t h) {
			return internal::schemaMap<Mode, Seen, KEY_T, DATA_T>(h);
		}
	};

	template<class KEY_T, class DATA_T, class HASH_T, ::u64 BLOCK>
	struct Serializer<::base::HashMap<KEY_T, DATA_T, HASH_T, BLOCK>> {
		using Hm = ::base::HashMap<KEY_T, DATA_T, HASH_T, BLOCK>;

		static constexpr Errc write(Writer auto& ar, const Hm& m) {
			if (const auto c = internal::writeLength<::std::pair<KEY_T, DATA_T>>(ar, m.size());
			    c != Errc::Ok)
				return c;
			for (const auto& pair: m) {
				if (const auto c = internal::dispatchWrite<KEY_T>(ar, pair.key); c != Errc::Ok)
					return c;
				if (const auto c = internal::dispatchWrite<DATA_T>(ar, pair.value); c != Errc::Ok)
					return c;
			}
			return Errc::Ok;
		}

		/**
		 * @brief maybePut takes both by value, so there is no fill path and the key and the
		 * value have to be movable - the same constraint the std map adapter carries.
		 */
		static constexpr Errc read(Reader auto& ar, Hm& m)
			requires(internal::BUILDABLE_V<KEY_T> && internal::BUILDABLE_V<DATA_T>) {
			::std::size_t n = 0;
			if (const auto c = internal::readLength<::std::pair<KEY_T, DATA_T>>(ar, n);
			    c != Errc::Ok)
				return c;

			m.clear();
			for (::std::size_t i = 0; i < n; ++i) {
				// Two statements, never two arguments of one call - argument evaluation
				// order is unspecified. See the note in std/map.hpp.
				auto key   = internal::dispatchMake<KEY_T>(ar);
				auto value = internal::dispatchMake<DATA_T>(ar);
				// maybePut rather than put: put PANICS on a repeated key, and a repeated
				// key is corrupt input - an error code, not a crash.
				if (!m.maybePut(::std::move(key), ::std::move(value))) return Errc::InvalidValue;
			}
			return Errc::Ok;
		}
	};

}  // namespace ser
