// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file query_failed_nodes_test.cpp
 * Failed query nodes (and the nodes depending on them) must not be part of the query graph saved
 * for the next compilation. The tests share the global query state and run in order.
 */

#include <base/types/ints.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/external/api.hpp>
#include <query_framework/input_query/query_input.hpp>
#include <query_framework/input_query/query_input_impl.hpp>
#include <query_framework/internal/query_graph/node_id.hpp>
#include <query_framework/internal/query_graph/node_id_ser.hpp>
#include <query_framework/internal/query_graph/query_graph.hpp>
#include <query_framework/module_flags/module_flags.hpp>
#include <query_framework/query_errors.hpp>
#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <query_framework/utils/simple_keys.hpp>
#include <ser/base/all.hpp>
#include <ser/ser.hpp>
#include <ser/std/all.hpp>
#include <tester/tester.hpp>

#include <algorithm>
#include <vector>

struct KeyOf_FailedNodesInput {
	u64 v;

	KeyOf_FailedNodesInput(u64 v): v(v) {}

	[[nodiscard]]
	query::QueryStableHash queryStablePerfectHash() const {
		return { v, 0, 0, 0 };
	}
};

DECLARE_QUERY_SIDE_INPUT(FailedNodesInput, KeyOf_FailedNodesInput);
IMPLEMENT_QUERY_SIDE_INPUT(FailedNodesInput);

DECLARE_QUERY(FailingQuery, query::U64Key, query::QResult<u64>, ({ .preserve_in_graph = true }));
DECLARE_QUERY(HandlesFailure, query::U64Key, query::QResult<u64>, ({ .preserve_in_graph = true }));
DECLARE_QUERY(CycleA, query::U64Key, query::QResult<u64>, ({ .preserve_in_graph = true }));
DECLARE_QUERY(CycleB, query::U64Key, query::QResult<u64>, ({ .preserve_in_graph = true }));
DECLARE_QUERY(HandlesCycle, query::U64Key, query::QResult<u64>, ({ .preserve_in_graph = true }));
DECLARE_QUERY(HealthyQuery, query::U64Key, query::QResult<u64>, ({ .preserve_in_graph = true }));

/** @brief Reads its input, then fails while `should_fail` is set. */
struct IMPLEMENT_QUERY(FailingQuery, query::QResult<u64>) {
	inline static bool should_fail = true;

	static auto provide(Context& ctx, QKey key) -> PResult {
		ctx.query<FailedNodesInput>({ key.value });
		if (should_fail) return query::Failed();
		return key.value;
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(FailingQuery);

/** @brief Succeeds even when FailingQuery fails, but its result depends on that failure. */
struct IMPLEMENT_QUERY(HandlesFailure, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		auto result = ctx.query<FailingQuery>(key);
		if (result.hasFailed()) return 0;
		return result.valueOrPanic();
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(HandlesFailure);

struct IMPLEMENT_QUERY(CycleA, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult { return ctx.query<CycleB>(key); }

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(CycleA);

struct IMPLEMENT_QUERY(CycleB, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult { return ctx.query<CycleA>(key); }

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(CycleB);

/** @brief Calls into the CycleA <-> CycleB cycle without being on it, and succeeds. */
struct IMPLEMENT_QUERY(HandlesCycle, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		auto result = ctx.query<CycleA>(key);
		if (result.hasFailed()) return 0;
		return result.valueOrPanic();
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(HandlesCycle);

struct IMPLEMENT_QUERY(HealthyQuery, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		ctx.query<FailedNodesInput>({ key.value });
		return key.value;
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(HealthyQuery);

namespace {
	constexpr u64 FAILING_INPUT = 1;
	constexpr u64 HEALTHY_INPUT = 2;

	/** @brief The NodeIDs of the graph that optAndSerializeQueryGraph() saves. */
	std::vector<query::internal::NodeID> savedNodes() {
		auto bytes   = query::external::optAndSerializeQueryGraph();
		auto reduced = ser::readOrPanicForce<query::internal::QueryGraph::ReducedGraphData>(bytes);
		return reduced.nodes;
	}

	template<typename Query>
	query::internal::NodeID nodeOf(u64 key) {
		return query::internal::makeNodeID<Query>(query::U64Key{ key });
	}

	query::internal::NodeID inputNodeOf(u64 key) {
		return query::internal::makeNodeID<FailedNodesInput>(KeyOf_FailedNodesInput{ key });
	}

	bool contains(const std::vector<query::internal::NodeID>& nodes, query::internal::NodeID node) {
		return std::ranges::find(nodes, node) != nodes.end();
	}
}

class QueryFailedNodesTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS QueryFailedNodesTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		query::setTrackReverseGraph(true);
		TESTER_ADD_TEST(failedNodesAreMarked);
		TESTER_ADD_TEST(savedGraphLeavesOutFailedNodesAndDependents);
		TESTER_ADD_TEST(invalidationClearsFailedMark);
	}

private:
	void failedNodesAreMarked() {
		ASSERT_EQUAL(query::entryPoint<HandlesFailure>({ FAILING_INPUT }).valueOrPanic(), 0);
		ASSERT_EQUAL(query::entryPoint<HandlesCycle>({ 1 }).valueOrPanic(), 0);
		ASSERT_EQUAL(
			query::entryPoint<HealthyQuery>({ HEALTHY_INPUT }).valueOrPanic(), HEALTHY_INPUT
		);

		const auto& state = query::Context::getState();
		ASSERT_TRUE(state.isNodeFailed(nodeOf<FailingQuery>(FAILING_INPUT)));
		ASSERT_TRUE(state.isNodeFailed(nodeOf<CycleA>(1)));
		ASSERT_TRUE(state.isNodeFailed(nodeOf<CycleB>(1)));

		ASSERT_TRUE(!state.isNodeFailed(nodeOf<HandlesFailure>(FAILING_INPUT)));
		ASSERT_TRUE(!state.isNodeFailed(nodeOf<HandlesCycle>(1)));
		ASSERT_TRUE(!state.isNodeFailed(nodeOf<HealthyQuery>(HEALTHY_INPUT)));
	}

	void savedGraphLeavesOutFailedNodesAndDependents() {
		const auto& graph = query::Context::getState().getGraph();
		// The live graph still holds every node, cycle included: only the saved one drops them.
		ASSERT_TRUE(graph.nodeExists(nodeOf<CycleA>(1)));
		ASSERT_TRUE(graph.nodeExists(nodeOf<CycleB>(1)));

		const auto saved = savedNodes();
		ASSERT_TRUE(!contains(saved, nodeOf<FailingQuery>(FAILING_INPUT)));
		ASSERT_TRUE(!contains(saved, nodeOf<HandlesFailure>(FAILING_INPUT)));
		ASSERT_TRUE(!contains(saved, nodeOf<CycleA>(1)));
		ASSERT_TRUE(!contains(saved, nodeOf<CycleB>(1)));
		ASSERT_TRUE(!contains(saved, nodeOf<HandlesCycle>(1)));

		ASSERT_TRUE(contains(saved, nodeOf<HealthyQuery>(HEALTHY_INPUT)));
		ASSERT_TRUE(contains(saved, inputNodeOf(HEALTHY_INPUT)));
	}

	void invalidationClearsFailedMark() {
		// The failing input changes, so the failed query and its dependent are invalidated.
		query::external::invalidateQueries({ query::external::InputData(
			FailedNodesInput::getID(), inputNodeOf(HEALTHY_INPUT).hash.val
		) });

		const auto& state = query::Context::getState();
		ASSERT_TRUE(!state.isNodeFailed(nodeOf<FailingQuery>(FAILING_INPUT)));

		ImplementationOf_FailingQuery::should_fail = false;
		ASSERT_EQUAL(
			query::entryPoint<HandlesFailure>({ FAILING_INPUT }).valueOrPanic(), FAILING_INPUT
		);
		ASSERT_TRUE(!state.isNodeFailed(nodeOf<FailingQuery>(FAILING_INPUT)));

		const auto saved = savedNodes();
		ASSERT_TRUE(contains(saved, nodeOf<FailingQuery>(FAILING_INPUT)));
		ASSERT_TRUE(contains(saved, nodeOf<HandlesFailure>(FAILING_INPUT)));
		// The cycle does not read any input, so it was not invalidated and is still left out.
		ASSERT_TRUE(!contains(saved, nodeOf<CycleA>(1)));
		ASSERT_TRUE(!contains(saved, nodeOf<HandlesCycle>(1)));
	}
};

TESTER_COMMON_MAIN("/src/common/query_framework/tests/");
