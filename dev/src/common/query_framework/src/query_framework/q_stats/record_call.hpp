// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file record_call.hpp
 * @brief The part of the query statistics used on every query call. Kept apart from q_stats.hpp,
 * so the call sites do not have to include the timer.
 */

#pragma once

#include <query_framework/internal/query_data/query_id.hpp>
#include <query_framework/module_flags/module_flags.hpp>

namespace query {

	namespace internal {
		/**
		 * @brief Counts one request for the result of @p query_id, even when USE_STATS is false.
		 * Use query::recordQueryCall instead, it costs nothing when the statistics are disabled.
		 */
		void addQueryCall(QueryID query_id);
	}

	/**
	 * @brief Counts one request for the result of a query, whether it hits the cache or not.
	 *
	 * Must be called from every place that asks the task pool for a query result: a query calling
	 * another query through its Context, and the entry point used by the outside world. The task
	 * pool answers a cache hit on its own, so the query implementation cannot count it.
	 * No-op when USE_STATS is false.
	 */
	inline void recordQueryCall(internal::QueryID query_id) {
		if constexpr (USE_STATS) internal::addQueryCall(query_id);
	}
}
