// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "q_stats.hpp"

#include <concurrent/base/collections/hash_map.hpp>
#include <concurrent/utils/cache_line.hpp>
#include <timer/timer.hpp>

#include <base/pointers/ref.hpp>

#include <iostream>

namespace query {

	timer::AtomicDuration total_red_green_sweep_time = timer::Duration::zero();
	timer::AtomicDuration total_graph_merge_time     = timer::Duration::zero();

	namespace {

		/**
		 * Tag used to emplace construct QueryStatData in the ConHashMap.
		 * @TODO: #2056 Remove this when ConHashMap supports proper in-place construction.
		 */
		struct QueryStatsDataConstructionTag final {};

		/**
		 * Data structure to hold statistics for a single query (not query call).
		 * Aligned to a cache line, so the counters (written by every call) do not share a line
		 * with the map node key (read by every lookup) or with another query's counters.
		 */
		struct alignas(concurrent::CACHE_LINE_SIZE) QueryStatsData final {
			std::atomic<u64>      num_calls          = 0;
			std::atomic<u64>      num_computations   = 0;
			std::atomic<u64>      num_provide_calls  = 0;
			timer::AtomicDuration total_compute_time = timer::Duration::zero();

			QueryStatsData(QueryStatsDataConstructionTag) {}
		};

		/**
		 * Map from QueryID to its statistics data.
		 */
		concurrent::ConHashMap<internal::QueryID, QueryStatsData> data;

		/**
		 * Get the statistics data for a specific query.
		 */
		Ref<QueryStatsData> getQueryStatData(internal::QueryID query_id) {
			// Single lock acquisition for both the "insert" and the "already present" case.
			QueryStatsData* result = nullptr;
			data.maybePutAndUpdate(
				query_id, QueryStatsDataConstructionTag{}, [&result](Ref<QueryStatsData> stats) {
					result = stats.get();
				}
			);
			return result;
		}
	}

	void internal::addQueryCall(QueryID query_id) {
		getQueryStatData(query_id)->num_calls.fetch_add(1, std::memory_order_relaxed);
	}

	ComputeStatsObject::ComputeStatsObject(internal::QueryID query_id): query_id(query_id) {
		getQueryStatData(query_id)->num_computations.fetch_add(1, std::memory_order_relaxed);
		this->compute_time.reset();
		this->compute_time.startMeasurement();
	}

	ComputeStatsObject::~ComputeStatsObject() {
		this->compute_time.endMeasurement();

		Ref data_ref = getQueryStatData(query_id);

		if (was_provide_call) data_ref->num_provide_calls.fetch_add(1, std::memory_order_relaxed);

		data_ref->total_compute_time.add(this->compute_time.duration());
	}

	std::optional<QueryStats> getQueryStats(internal::QueryID query_id) {
		std::optional<QueryStats> result;
		data.maybeCallOn(query_id, [&result](Ref<QueryStatsData> stats) {
			result = QueryStats{
				.num_calls          = stats->num_calls.load(std::memory_order_relaxed),
				.num_computations   = stats->num_computations.load(std::memory_order_relaxed),
				.num_provide_calls  = stats->num_provide_calls.load(std::memory_order_relaxed),
				.total_compute_time = stats->total_compute_time.toDuration(),
			};
		});
		return result;
	}

	void printStats() {
		std::cerr << "=== Query Framework Per Query Statistics ===\n\n";
		for (const auto& [query_id, stat_data]: data) {
			std::cerr << "Query ID: " << query_id.getData().name << "\n";
			std::cerr << "    Number of Calls:        "
			          << stat_data.num_calls.load(std::memory_order_relaxed) << "\n";
			std::cerr << "    Number of Computations: "
			          << stat_data.num_computations.load(std::memory_order_relaxed) << "\n";
			std::cerr << "    Number of P-Calls:      "
			          << stat_data.num_provide_calls.load(std::memory_order_relaxed) << "\n";
			std::cerr << "    Total Compute Time:     ";
			timer::printAs(
				std::cerr, stat_data.total_compute_time.toDuration(), timer::TimeUnit::Milliseconds
			);
			std::cerr << "\n\n";
		}

		std::cerr << "=== Query Framework Other Statistics ===\n\n";
		std::cerr << "Total time spent in red-green sweeps: ";
		timer::printAs(
			std::cerr, total_red_green_sweep_time.toDuration(), timer::TimeUnit::Milliseconds
		);
		std::cerr << "\n";

		std::cerr << "Total time spent in graph merges: ";
		timer::printAs(
			std::cerr, total_graph_merge_time.toDuration(), timer::TimeUnit::Milliseconds
		);
		std::cerr << "\n\n";
	}
}
