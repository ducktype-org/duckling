// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/comptime/type_list.hpp>
#include <base/types/ints.hpp>

#include <query_framework/internal/query_graph/node_id.hpp>
#include <ser/base/types.hpp>  // IWYU pragma: keep - the base::Bit256 adapter KeyHash needs
#include <ser/hash.hpp>
#include <ser/ser.hpp>
#include <ser/traits.hpp>

#include <cstddef>
#include <cstdint>

/**
 * @file
 * @brief `ser` support for QueryID and NodeID.
 * @details Kept out of query_id.hpp and node_id.hpp on purpose: those reach every query TU through
 * context.hpp, while only a few TUs serialize the ids. Include this where they are written or
 * read. Neither type is an aggregate, so a TU that forgets it gets a compile error, never a
 * different format.
 *
 * The format is the one SER_DESCRIBE_MAKE gave them in the class - the query id as its integer,
 * a NodeID as the query id followed by the key hash - and so is the schema hash: each declares
 * the same field list a described struct would have.
 */

/** @brief QueryID: its underlying integer. */
template<>
struct ser::Serializer<query::internal::QueryID> {
	using QueryID = query::internal::QueryID;

	static constexpr Errc write(Writer auto& ar, const QueryID& q) { return ar(q.val); }

	static QueryID make(Reader auto& ar) { return QueryID{ subMake<u64>(ar) }; }
};

template<>
struct ser::MinSerializedSize<query::internal::QueryID> {
	static constexpr ::std::size_t VALUE = sizeof(u64);
};

template<>
struct ser::Schema<query::internal::QueryID> {
	template<class Mode, class Seen>
	static consteval ::std::uint64_t mix(::std::uint64_t h) {
		return internal::schemaStruct<query::internal::QueryID, Mode, Seen>(
			h, ::base::TypeList<u64>{}
		);
	}
};

/** @brief NodeID: the query id, then the key hash. */
template<>
struct ser::Serializer<query::internal::NodeID> {
	using NodeID  = query::internal::NodeID;
	using QueryID = query::internal::QueryID;
	using KeyHash = query::internal::KeyHash;

	static constexpr Errc write(Writer auto& ar, const NodeID& n) { return ar(n.q_id, n.hash); }

	static NodeID make(Reader auto& ar) {
		// Braces, so the query id is read before the hash.
		return NodeID{ subMake<QueryID>(ar), subMake<KeyHash>(ar) };
	}
};

template<>
struct ser::MinSerializedSize<query::internal::NodeID> {
	static constexpr ::std::size_t VALUE = MIN_SERIALIZED_SIZE_V<query::internal::QueryID>
	                                     + MIN_SERIALIZED_SIZE_V<query::internal::KeyHash>;
};

template<>
struct ser::Schema<query::internal::NodeID> {
	template<class Mode, class Seen>
	static consteval ::std::uint64_t mix(::std::uint64_t h) {
		return internal::schemaStruct<query::internal::NodeID, Mode, Seen>(
			h, ::base::TypeList<query::internal::QueryID, query::internal::KeyHash>{}
		);
	}
};
