// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/types/ints.hpp>

#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/q_stats/q_stats.hpp>
#include <query_framework/query_int.hpp>
#include <query_framework/standard_query/query_cache_macros.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <query_framework/utils/simple_keys.hpp>
#include <tester/tester.hpp>

DECLARE_QUERY(StatsFibonacci, query::U64Key, u64, ({ .uses_qresult = false }));

struct IMPLEMENT_QUERY(StatsFibonacci, u64) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		if (key.value < 2) return key.value;
		return ctx.query<StatsFibonacci>({ key.value - 1 })
		     + ctx.query<StatsFibonacci>({ key.value - 2 });
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(StatsFibonacci);

DECLARE_QUERY(StatsScheduledFibonacci, query::U64Key, u64, ({ .uses_qresult = false }));

struct IMPLEMENT_QUERY(StatsScheduledFibonacci, u64) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		auto handle = ctx.schedule<StatsFibonacci>(key);
		return ctx.await<StatsFibonacci>(handle);
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(StatsScheduledFibonacci);

class QueryStatsTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS QueryStatsTest


public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(recordingApiTest);
		TESTER_ADD_TEST(cacheHitsAreCountedAsCallsTest);
	}

private:
	static bool fakeEraseFunction(query::QueryStableHash) { return false; }

	static query::internal::QueryID getFakeQueryID() {
		static const query::internal::QueryID fake_query_id = query::internal::registerQuery(
			query::internal::QueryData(
				query::internal::QueryKind::Normal,
				"QueryStatsTestFakeQuery",
				query::internal::QueryTags{ .used_hashes  = query::UsedHashes::UnstableHash,
				                            .uses_qresult = false },
				query::internal::QueryCacheData{ .erase_function = &fakeEraseFunction }
			)
		);
		return fake_query_id;
	}

	/** Calls and computations are counted apart: a call that hits the cache computes nothing. */
	void recordingApiTest() {
		const auto query_id = getFakeQueryID();
		ASSERT_TRUE(!query::getQueryStats(query_id).has_value());

		for (int i = 0; i < 3; i++) query::internal::addQueryCall(query_id);
		{
			query::ComputeStatsObject provide_computation(query_id);
			provide_computation.was_provide_call = true;
		}
		{ query::ComputeStatsObject disk_load_computation(query_id); }

		auto stats = query::getQueryStats(query_id);
		ASSERT_TRUE(stats.has_value());
		ASSERT_EQUAL(stats->num_calls, 3);
		ASSERT_EQUAL(stats->num_computations, 2);
		ASSERT_EQUAL(stats->num_provide_calls, 1);
	}

	/**
	 * The entry point, `ctx.query` and `ctx.schedule` each count a call, also when the task pool
	 * answers it from the cache; only cache misses reach the query implementation.
	 */
	void cacheHitsAreCountedAsCallsTest() {
		ASSERT_EQUAL(query::entryPoint<StatsFibonacci>({ 10 }), 55);
		ASSERT_EQUAL(query::entryPoint<StatsFibonacci>({ 10 }), 55);
		ASSERT_EQUAL(query::entryPoint<StatsScheduledFibonacci>({ 10 }), 55);

		auto fib_stats       = query::getQueryStats(StatsFibonacci::getID());
		auto scheduled_stats = query::getQueryStats(StatsScheduledFibonacci::getID());

		if constexpr (not query::USE_STATS) {
			ASSERT_TRUE(!fib_stats.has_value());
			ASSERT_TRUE(!scheduled_stats.has_value());
			return;
		}

		ASSERT_TRUE(fib_stats.has_value());
		ASSERT_TRUE(scheduled_stats.has_value());

		// fib(0..10) are each computed once. fib(2..10) each query their two predecessors (18
		// `ctx.query` calls), plus 2 entry point calls and 1 `ctx.schedule` call.
		ASSERT_EQUAL(fib_stats->num_calls, 21);
		ASSERT_EQUAL(fib_stats->num_computations, 11);
		ASSERT_EQUAL(fib_stats->num_provide_calls, 11);

		ASSERT_EQUAL(scheduled_stats->num_calls, 1);
		ASSERT_EQUAL(scheduled_stats->num_computations, 1);
		ASSERT_EQUAL(scheduled_stats->num_provide_calls, 1);
	}
};

TESTER_COMMON_MAIN("/src/common/query_framework/tests/");
