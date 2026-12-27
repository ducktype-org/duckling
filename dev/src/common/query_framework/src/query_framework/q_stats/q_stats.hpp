// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * Various statistics collected during query framework operation.
 * Statistics include time spent in queries, number of calls (cache hits included), computations
 * and provide calls, time spent in red-green sweeps etc.
 */

#pragma once

#include <timer/timer.hpp>  // @TODO #404: relax it, so query does not leak timer

#include <base/types/ints.hpp>

#include <query_framework/internal/query_data/query_id.hpp>
#include <query_framework/module_flags/module_flags.hpp>  // IWYU pragma: export (for USE_STATS)
#include <query_framework/q_stats/record_call.hpp>        // IWYU pragma: export

#include <optional>

namespace query {

	/**
	 * Total time spent in red-green sweeps across all queries.
	 */
	extern timer::AtomicDuration total_red_green_sweep_time;

	/**
	 * Total time spent in graph merges across all queries.
	 */
	extern timer::AtomicDuration total_graph_merge_time;

	/**
	 * @brief Statistics collected for a single query (not a single query call).
	 */
	struct QueryStats final {
		/** Requests for the query result, cache hits included. */
		u64 num_calls = 0;
		/** Calls that missed the in-memory cache and had to compute the result. */
		u64 num_computations = 0;
		/** Computations that ran provide() (the rest loaded the result from disk). */
		u64 num_provide_calls = 0;
		/** Total time of all computations (nested query calls included). */
		timer::Duration total_compute_time = timer::Duration::zero();
	};

	/**
	 * @brief RAII object collecting statistics about one computation of a query, that is a call
	 * that missed the in-memory cache.
	 * Should encapsulate the entire computation: the disk load or the provide() call.
	 */
	struct ComputeStatsObject final {
		internal::QueryID query_id;
		bool              was_provide_call = false;

		timer::TimeMeasurement compute_time = {};

		/**
		 * @brief Call when the computation starts.
		 */
		explicit ComputeStatsObject(internal::QueryID query_id);

		ComputeStatsObject(const ComputeStatsObject&)            = delete;
		ComputeStatsObject& operator=(const ComputeStatsObject&) = delete;

		/**
		 * @brief Call when the computation ends.
		 */
		~ComputeStatsObject();
	};

	/**
	 * @brief Mock struct used in query implementations when statistics are disabled.
	 */
	struct NoComputeStats final {
		explicit NoComputeStats(internal::QueryID) {}

		bool was_provide_call = false;
	};

	/**
	 * @brief Statistics collected so far for @p query_id, or an empty optional when nothing was
	 * recorded for it.
	 */
	std::optional<QueryStats> getQueryStats(internal::QueryID query_id);

	/**
	 * Print collected statistics to the cerr.
	 */
	void printStats();
}
