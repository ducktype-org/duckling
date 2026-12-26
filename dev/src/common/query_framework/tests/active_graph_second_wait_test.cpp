// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file active_graph_second_wait_test.cpp
 * A thread waits twice from one stack, and the second wait happens while the frames below it are
 * still in the ActiveGraph from the first one.
 *
 * A computes B inline. B waits on X, computed by a second worker, then computes C inline, and C
 * waits on Y, computed by a third worker. X and Y read the size of the ActiveGraph to return only
 * after the waiting thread has put its frames there, so that both calls really wait.
 */

#include <base/except/exceptions.hpp>
#include <base/types/ints.hpp>

#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/internal/context_access.hpp>
#include <query_framework/internal/query_graph/active_graph.hpp>
#include <query_framework/internal/query_graph/query_state.hpp>
#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <query_framework/utils/simple_keys.hpp>
#include <tester/tester.hpp>

#include <atomic>
#include <chrono>
#include <thread>

constexpr u64 WORKER_COUNT = 3;

/**
 * Number of X and Y queries that started in the current run.
 */
std::atomic<u64> side_queries_started{ 0 };

/**
 * Whether A started in the current run.
 */
std::atomic<bool> a_started{ false };

/**
 * Whether Y closes a cycle by querying A, instead of waiting for C.
 */
std::atomic<bool> y_closes_cycle{ false };

/**
 * Set when a wait in spinUntil() ran out of time.
 */
std::atomic<bool> timed_out{ false };

/**
 * Spins until @p condition holds. After 10 seconds it sets timed_out and returns, so that a
 * wrong ActiveGraph fails the test instead of hanging it.
 */
template<typename Condition>
void spinUntil(Condition condition) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (not condition()) {
		if (std::chrono::steady_clock::now() > deadline) {
			timed_out = true;
			return;
		}
		std::this_thread::yield();
	}
}

u64 activeGraphSize() {
	return query::internal::ContextAccess::getState()->getActiveGraph()->size();
}

DECLARE_QUERY(SecondWaitA, query::U64Key, query::QResult<u64>, ({}));
DECLARE_QUERY(SecondWaitB, query::U64Key, query::QResult<u64>, ({}));
DECLARE_QUERY(SecondWaitC, query::U64Key, query::QResult<u64>, ({}));
DECLARE_QUERY(SecondWaitX, query::U64Key, query::QResult<u64>, ({}));
DECLARE_QUERY(SecondWaitY, query::U64Key, query::QResult<u64>, ({}));

struct IMPLEMENT_QUERY(SecondWaitA, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		a_started = true;
		// X and Y must be in progress on the other workers, or B and C would compute them inline.
		spinUntil([] { return side_queries_started.load() == 2; });
		return ctx.query<SecondWaitB>(key);
	}

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(SecondWaitB, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		auto x = ctx.query<SecondWaitX>(key);
		auto c = ctx.query<SecondWaitC>(key);
		if (x.hasFailed() or c.hasFailed()) return query::Failed();
		return x.valueOrPanic() + c.valueOrPanic();
	}

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(SecondWaitC, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult { return ctx.query<SecondWaitY>(key); }

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(SecondWaitX, query::QResult<u64>) {
	static auto provide(Context& /*ctx*/, QKey /*key*/) -> PResult {
		++side_queries_started;
		// The first wait puts A and B.
		spinUntil([] { return activeGraphSize() >= 2; });
		return u64{ 1 };
	}

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(SecondWaitY, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		++side_queries_started;
		if (y_closes_cycle) {
			spinUntil([] { return a_started.load(); });
			return ctx.query<SecondWaitA>(key);
		}
		// The second wait puts B and C; A is still there from the first one.
		spinUntil([] { return activeGraphSize() >= 3; });
		return u64{ 2 };
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(SecondWaitA);
QUERY_IMPLEMENTATION_BOILERPLATE(SecondWaitB);
QUERY_IMPLEMENTATION_BOILERPLATE(SecondWaitC);
QUERY_IMPLEMENTATION_BOILERPLATE(SecondWaitX);
QUERY_IMPLEMENTATION_BOILERPLATE(SecondWaitY);

class ActiveGraphSecondWaitTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS ActiveGraphSecondWaitTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(secondWaitTest);
		TESTER_ADD_TEST(secondWaitClosesCycleTest);
	}

private:
	static constexpr u64 REPEAT_COUNT = 100;

	void beforeAll() override { concurrent::worker::setWorkerCount(WORKER_COUNT); }

	struct RunResult {
		query::QResult<u64> a;
		query::QResult<u64> x;
		query::QResult<u64> y;
		u64                 error_count;
	};

	/**
	 * @brief Runs A, X and Y as entry points, one per worker, with keys @p run.
	 */
	RunResult runOnce(u64 run, bool closes_cycle) {
		side_queries_started = 0;
		a_started            = false;
		y_closes_cycle       = closes_cycle;
		timed_out            = false;

		auto x_handle = query::scheduleEntryPoint<SecondWaitX>(query::U64Key{ run });
		auto y_handle = query::scheduleEntryPoint<SecondWaitY>(query::U64Key{ run });
		auto a_handle = query::scheduleEntryPoint<SecondWaitA>(query::U64Key{ run });

		RunResult result{
			.a           = query::awaitEntryPoint<SecondWaitA>(a_handle),
			.x           = query::awaitEntryPoint<SecondWaitX>(x_handle),
			.y           = query::awaitEntryPoint<SecondWaitY>(y_handle),
			.error_count = query::Context::dumpToOneLoggerAndClear()->errorCount(),
		};

		assertTrue(not timed_out, "A query waited 10 s for the active graph");
		assertTrue(activeGraphSize() == 0, "The active graph is not empty after the run");
		return result;
	}

	/**
	 * The second wait puts only B and C: putting A again would panic, as A is still in the graph.
	 */
	void secondWaitTest() {
		for (u64 run = 0; run < REPEAT_COUNT; run++) {
			auto result = runOnce(run, false);
			assertTrue(result.a.hasValue() and result.a.valueOrPanic() == 3, "A should be 1 + 2");
			assertTrue(result.error_count == 0, "No cycle should be reported");
		}
	}

	/**
	 * Y queries A, which closes the cycle A -> B -> C -> Y -> A on the second wait. The edge of A
	 * comes from the first wait.
	 */
	void secondWaitClosesCycleTest() {
		for (u64 run = REPEAT_COUNT; run < 2 * REPEAT_COUNT; run++) {
			auto result = runOnce(run, true);
			assertTrue(result.a.hasFailed(), "A is on the cycle and should fail");
			assertTrue(result.y.hasFailed(), "Y is on the cycle and should fail");
			assertTrue(result.x.hasValue(), "X is not on the cycle and should succeed");
			assertTrue(result.error_count >= 1, "The cycle should be reported");
		}
	}
};

TESTER_COMMON_MAIN("/src/common/query_framework/tests/");
