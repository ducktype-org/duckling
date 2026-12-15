// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "../abstract_type.hpp"
#include "../type_properties.hpp"

#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>

namespace compiler::tsh {
	using QueryTypeProperties_Result = query::QResult<TypeProperties>;

	/**
	 * @brief Query the properties of a type, such as whether it is copyable. They are computed
	 * from the properties of the types it holds, e.g. its fields or components.
	 * Fails if the type is a class which contains itself without a `box` or a `ref` in between.
	 * @note A class can contain itself through a `box` or a `ref`. So the properties of a class
	 * are computed together for all the classes reachable from it, rather than by asking this
	 * query for the types it holds, which would then make the query depend on itself.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QueryTypeProperties, AbstractType, CRef<QueryTypeProperties_Result>, ({}))
}
