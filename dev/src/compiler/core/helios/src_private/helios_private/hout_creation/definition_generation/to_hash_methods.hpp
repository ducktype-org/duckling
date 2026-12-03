// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/hout/hout.hpp>
#include <helios/tsh/types.hpp>

#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>

namespace compiler::helios::defgen {
	/**
	 * @brief Get the symbol of the toHash method for a type.
	 */
	SymID toHashSymForType(query::Context& ctx, tsh::AbstractType type);

	/**
	 * @brief Get the symbol of the generated toHash method for a type.
	 * Note that this symbol should not be used if the user implemented their own toHash.
	 */
	SymID generatedToHashSymForType(query::Context& ctx, tsh::AbstractType type);

	/**
	 * @brief Checks whether the hashing primitives the generated `toHash` methods are built from
	 * are available, i.e. whether a standard library is present. Never logs an error.
	 */
	bool isHashingPresent(query::Context& ctx);

	/**
	 * @brief Get the compiler-generated HOUT representation of the toHash method for a type.
	 *
	 * The generated method mirrors the generated `toString`: a scalar is hashed by a primitive of
	 * `core.containers.hashing`, and a compound value combines the hashes of its parts with
	 * `hashing.combine` in place of concatenating their strings.
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QueryToHashMethod, tsh::AbstractType, CRef<query::QResult<HOUTFunction>>, ({}));
}
