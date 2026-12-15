// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file query_cycle_graph_test.cpp
 * Tests of how a query cycle is kept in the query graph: the cycle is rewritten into a star around
 * a new center node, so the graph stays acyclic while every node of the cycle keeps the
 * dependencies of the whole cycle.
 *
 * The query state is global and the previous graph can be set only once, so every test uses its
 * own keys and the test that saves and reloads the graph runs last.
 */

#include <base/except/exceptions.hpp>
#include <base/types/ints.hpp>

#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/external/api.hpp>
#include <query_framework/input_query/query_input.hpp>
#include <query_framework/input_query/query_input_impl.hpp>
#include <query_framework/internal/context_access.hpp>
#include <query_framework/internal/query_graph/node_making.hpp>
#include <query_framework/internal/query_graph/query_graph.hpp>
#include <query_framework/internal/query_graph/query_state.hpp>
#include <query_framework/module_flags/module_flags.hpp>
#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <query_framework/utils/simple_keys.hpp>
#include <tester/tester.hpp>

#include <algorithm>
#include <functional>
#include <vector>

using query::internal::NodeID;
using query::internal::QueryGraph;

// Inputs the cycles depend on, so a cycle can be invalidated or turned red.
DECLARE_QUERY_SIDE_INPUT(CycleInput, query::U64Key);

// Offsets of the inputs used by the cycles, added to the key of a test (all keys are below 1000).
constexpr u64 TWO_CYCLE_B_INPUT   = 1'000;
constexpr u64 THREE_CYCLE_2_INPUT = 2'000;
constexpr u64 SELF_CYCLE_INPUT    = 3'000;

// All queries are stable hashed and preserved, so they survive the graph reduction and can be
// looked up in the previous graph.
DECLARE_QUERY(
	TwoCycleA,
	query::U64Key,
	query::QResult<u64>,
	({ .used_hashes = query::UsedHashes::StableHash, .preserve_in_graph = true })
);
DECLARE_QUERY(
	TwoCycleB,
	query::U64Key,
	query::QResult<u64>,
	({ .used_hashes = query::UsedHashes::StableHash, .preserve_in_graph = true })
);
DECLARE_QUERY(
	ThreeCycle1,
	query::U64Key,
	query::QResult<u64>,
	({ .used_hashes = query::UsedHashes::StableHash, .preserve_in_graph = true })
);
DECLARE_QUERY(
	ThreeCycle2,
	query::U64Key,
	query::QResult<u64>,
	({ .used_hashes = query::UsedHashes::StableHash, .preserve_in_graph = true })
);
DECLARE_QUERY(
	ThreeCycle3,
	query::U64Key,
	query::QResult<u64>,
	({ .used_hashes = query::UsedHashes::StableHash, .preserve_in_graph = true })
);
DECLARE_QUERY(
	SelfCycle,
	query::U64Key,
	query::QResult<u64>,
	({ .used_hashes = query::UsedHashes::StableHash, .preserve_in_graph = true })
);

// Calls both TwoCycleA and ThreeCycle1 and handles their failure, so it succeeds.
DECLARE_QUERY(
	CycleParent,
	query::U64Key,
	u64,
	({ .used_hashes       = query::UsedHashes::StableHash,
	   .preserve_in_graph = true,
	   .uses_qresult      = false })
);

// A -> In(k), A -> B, B -> In(k + TWO_CYCLE_B_INPUT), B -> A
struct IMPLEMENT_QUERY(TwoCycleA, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		ctx.query<CycleInput>(key);
		return ctx.query<TwoCycleB>(key);
	}

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(TwoCycleB, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		ctx.query<CycleInput>({ key.value + TWO_CYCLE_B_INPUT });
		return ctx.query<TwoCycleA>(key);
	}

	QUERY_AUTO_CACHE_COPY
};

// 1 -> 2 -> 3 -> 1, and only 2 -> In(k + THREE_CYCLE_2_INPUT)
struct IMPLEMENT_QUERY(ThreeCycle1, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult { return ctx.query<ThreeCycle2>(key); }

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(ThreeCycle2, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		ctx.query<CycleInput>({ key.value + THREE_CYCLE_2_INPUT });
		return ctx.query<ThreeCycle3>(key);
	}

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(ThreeCycle3, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult { return ctx.query<ThreeCycle1>(key); }

	QUERY_AUTO_CACHE_COPY
};

// S -> In(k + SELF_CYCLE_INPUT), S -> S
struct IMPLEMENT_QUERY(SelfCycle, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		ctx.query<CycleInput>({ key.value + SELF_CYCLE_INPUT });
		return ctx.query<SelfCycle>(key);
	}

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(CycleParent, u64) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		u64 failed_count = 0;
		if (ctx.query<TwoCycleA>(key).hasFailed()) failed_count++;
		if (ctx.query<ThreeCycle1>(key).hasFailed()) failed_count++;
		return failed_count;
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(TwoCycleA);
QUERY_IMPLEMENTATION_BOILERPLATE(TwoCycleB);
QUERY_IMPLEMENTATION_BOILERPLATE(ThreeCycle1);
QUERY_IMPLEMENTATION_BOILERPLATE(ThreeCycle2);
QUERY_IMPLEMENTATION_BOILERPLATE(ThreeCycle3);
QUERY_IMPLEMENTATION_BOILERPLATE(SelfCycle);
QUERY_IMPLEMENTATION_BOILERPLATE(CycleParent);
IMPLEMENT_QUERY_SIDE_INPUT(CycleInput);

namespace {
	template<typename Q>
	NodeID node(u64 key) {
		return query::internal::makeNodeID<Q>(query::U64Key{ key });
	}

	NodeID input(u64 key) { return node<CycleInput>(key); }

	std::vector<NodeID> sorted(std::vector<NodeID> nodes) {
		std::ranges::sort(nodes, std::less<>{});
		return nodes;
	}

	bool contains(const std::vector<NodeID>& nodes, NodeID node) {
		return std::ranges::find(nodes, node) != nodes.end();
	}

	bool isInGraph(NodeID node) {
		return contains(query::internal::ContextAccess::getState()->getGraph().getAllNodes(), node);
	}
}

class QueryCycleGraphTest final: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS QueryCycleGraphTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		query::setTrackReverseGraph(true);
		TESTER_ADD_TEST(twoCycleIsAStar);
		TESTER_ADD_TEST(threeCycleIsAStar);
		TESTER_ADD_TEST(selfCycleIsAStar);
		TESTER_ADD_TEST(collapsingAStarAgainChangesNothing);
		TESTER_ADD_TEST(collapsingWhatIsNotACyclePanics);
		TESTER_ADD_TEST(dependentsReachTheWholeCycle);
		TESTER_ADD_TEST(invalidationRemovesTheWholeCycle);
		// Sets the previous graph, which can be done only once, so it has to be the last test.
		TESTER_ADD_TEST(savedGraphKeepsColorsOfTheCycle);
	}

private:
	/**
	 * @brief Checks that the cycle @p members of @p graph is a star: every node of it depends only
	 * on one cycle center, and the center depends on @p external_deps.
	 */
	void assertStar(
		const QueryGraph&          graph,
		const std::vector<NodeID>& members,
		const std::vector<NodeID>& external_deps
	) {
		const auto deps_of = [&graph](NodeID graph_node) {
			return sorted(graph.getDirectDependencies(graph_node));
		};

		const auto first_deps = deps_of(members.front());
		ASSERT_TRUE(first_deps.size() == 1);
		const NodeID center = first_deps.front();
		ASSERT_TRUE(QueryGraph::isCycleCenter(center));

		for (const auto& member: members) ASSERT_TRUE(deps_of(member) == first_deps);
		ASSERT_TRUE(deps_of(center) == sorted(external_deps));
	}

	void assertStar(const std::vector<NodeID>& members, const std::vector<NodeID>& external_deps) {
		assertStar(query::internal::ContextAccess::getState()->getGraph(), members, external_deps);
	}

	void twoCycleIsAStar() {
		constexpr u64 KEY = 1;
		ASSERT_TRUE(query::entryPoint<TwoCycleA>({ KEY }).hasFailed());

		assertStar(
			{ node<TwoCycleA>(KEY), node<TwoCycleB>(KEY) },
			{ input(KEY), input(KEY + TWO_CYCLE_B_INPUT) }
		);
	}

	void threeCycleIsAStar() {
		constexpr u64 KEY = 2;
		ASSERT_TRUE(query::entryPoint<ThreeCycle1>({ KEY }).hasFailed());

		assertStar(
			{ node<ThreeCycle1>(KEY), node<ThreeCycle2>(KEY), node<ThreeCycle3>(KEY) },
			{ input(KEY + THREE_CYCLE_2_INPUT) }
		);
	}

	void selfCycleIsAStar() {
		constexpr u64 KEY = 3;
		ASSERT_TRUE(query::entryPoint<SelfCycle>({ KEY }).hasFailed());

		assertStar({ node<SelfCycle>(KEY) }, { input(KEY + SELF_CYCLE_INPUT) });
	}

	/**
	 * @brief A graph where A -> B, A -> In, B -> A and B -> In, read from its reduced form, so
	 * collapseCycle() can be called on it directly.
	 */
	static QueryGraph twoCycleGraph(NodeID a, NodeID b, NodeID in) {
		auto graph = QueryGraph::fromReducedGraphData(
			{
				.nodes     = { a, b, in },
				.adjacency = { { 1, 2 }, { 0, 2 }, {} },
			}
		);
		return std::move(graph).value();
	}

	/**
	 * @brief Every worker that detects a cycle collapses it, each starting from its own node; the
	 * second time the cycle is already a star and nothing changes.
	 */
	void collapsingAStarAgainChangesNothing() {
		constexpr u64 KEY = 8;
		const NodeID  a   = node<TwoCycleA>(KEY);
		const NodeID  b   = node<TwoCycleB>(KEY);
		const NodeID  in  = input(KEY);

		auto graph = twoCycleGraph(a, b, in);
		graph.collapseCycle(std::vector<NodeID>{ a, b });
		assertStar(graph, { a, b }, { in });

		const auto center = graph.getDirectDependencies(a).front();
		graph.collapseCycle(std::vector<NodeID>{ b, a });
		assertStar(graph, { a, b }, { in });
		ASSERT_TRUE(graph.getDirectDependencies(a).front() == center);
		ASSERT_TRUE(graph.getAllNodes().size() == 4);
	}

	/**
	 * @brief Nodes that are neither a cycle nor a star are not collapsed.
	 */
	void collapsingWhatIsNotACyclePanics() {
#if defined(BUILD_TYPE_DEV)
		constexpr u64 KEY = 9;
		const NodeID  a   = node<TwoCycleA>(KEY);
		const NodeID  b   = node<TwoCycleB>(KEY);
		const NodeID  in  = input(KEY);

		// A -> B, B -> A, but A, In, B is not the order of the cycle.
		auto graph = twoCycleGraph(a, b, in);
		assertThrows<base::Panic>(
			[&]() { graph.collapseCycle(std::vector<NodeID>{ a, in, b }); },
			"A list of nodes that is not a cycle was collapsed."
		);

		// Only A -> In and B -> A: there is no cycle at all.
		auto acyclic = QueryGraph::fromReducedGraphData(
			{
				.nodes     = { a, b, in },
				.adjacency = { { 2 }, { 0 }, {} },
			}
		);
		assertThrows<base::Panic>(
			[&]() { acyclic.value().collapseCycle(std::vector<NodeID>{ a, b }); },
			"Nodes that do not form a cycle were collapsed."
		);
#endif
	}

	/**
	 * @brief Every node of a cycle and its parent depend on an input of any node of the cycle.
	 */
	void dependentsReachTheWholeCycle() {
		constexpr u64 KEY = 4;
		ASSERT_TRUE(query::entryPoint<CycleParent>({ KEY }) == 2);

		const auto& graph = query::internal::ContextAccess::getState()->getGraph();

		for (const u64 input_key: { KEY, KEY + TWO_CYCLE_B_INPUT }) {
			const auto dependents
			    = graph.getDependentNodes({ input(input_key) }).dependents_recursive;
			ASSERT_TRUE(contains(dependents, node<TwoCycleA>(KEY)));
			ASSERT_TRUE(contains(dependents, node<TwoCycleB>(KEY)));
			ASSERT_TRUE(contains(dependents, node<CycleParent>(KEY)));
			ASSERT_TRUE(not contains(dependents, node<ThreeCycle1>(KEY)));
		}

		const auto dependents
		    = graph.getDependentNodes({ input(KEY + THREE_CYCLE_2_INPUT) }).dependents_recursive;
		ASSERT_TRUE(contains(dependents, node<ThreeCycle1>(KEY)));
		ASSERT_TRUE(contains(dependents, node<ThreeCycle2>(KEY)));
		ASSERT_TRUE(contains(dependents, node<ThreeCycle3>(KEY)));
		ASSERT_TRUE(contains(dependents, node<CycleParent>(KEY)));
		ASSERT_TRUE(not contains(dependents, node<TwoCycleA>(KEY)));
	}

	/**
	 * @brief Invalidating an input of one node of a cycle removes the whole cycle and its parent.
	 */
	void invalidationRemovesTheWholeCycle() {
		constexpr u64 KEY = 5;
		ASSERT_TRUE(query::entryPoint<CycleParent>({ KEY }) == 2);

		// Only In(KEY + TWO_CYCLE_B_INPUT) is gone: it is a dependency of TwoCycleB only.
		const auto removed = input(KEY + TWO_CYCLE_B_INPUT);
		query::external::invalidateQueries(
			{}, std::vector<query::external::InputData>{ { removed.q_id, removed.hash.val } }
		);

		ASSERT_TRUE(not isInGraph(node<TwoCycleA>(KEY)));
		ASSERT_TRUE(not isInGraph(node<TwoCycleB>(KEY)));
		ASSERT_TRUE(not isInGraph(node<CycleParent>(KEY)));
		ASSERT_TRUE(isInGraph(node<ThreeCycle1>(KEY)));
		ASSERT_TRUE(isInGraph(node<ThreeCycle2>(KEY)));
		ASSERT_TRUE(isInGraph(node<ThreeCycle3>(KEY)));
	}

	/**
	 * @brief A graph with cycles can be saved and read back, and the red-green sweep gives every
	 * node of a cycle the color of the whole cycle.
	 */
	void savedGraphKeepsColorsOfTheCycle() {
		constexpr u64 UNCHANGED = 6;
		constexpr u64 CHANGED   = 7;
		ASSERT_TRUE(query::entryPoint<CycleParent>({ UNCHANGED }) == 2);
		ASSERT_TRUE(query::entryPoint<CycleParent>({ CHANGED }) == 2);

		auto state = query::internal::ContextAccess::getState();

		// Every input of the saved graph is still there, except the input of TwoCycleA(CHANGED).
		const auto                              changed_input = input(CHANGED);
		std::vector<query::external::InputData> inputs;
		for (const auto& graph_node: state->getGraph().getAllNodes()) {
			if (!graph_node.q_id.getData().isInputQuery() || graph_node == changed_input) continue;
			inputs.emplace_back(graph_node.q_id, graph_node.hash.val);
		}

		const auto bytes = query::external::optAndSerializeQueryGraph();
		query::external::setPreviousGraphFromRawBytes(bytes);
		query::external::markPreviousGraphNodesInputs(std::move(inputs));

		const auto color = [&state](NodeID graph_node) { return state->redGreenSweep(graph_node); };
		using Color      = query::internal::QueryState::PrevColor;

		// Nothing changed: the cycles and the parent that handled their failure are green.
		ASSERT_TRUE(color(node<TwoCycleA>(UNCHANGED)) == Color::Green);
		ASSERT_TRUE(color(node<TwoCycleB>(UNCHANGED)) == Color::Green);
		ASSERT_TRUE(color(node<ThreeCycle1>(UNCHANGED)) == Color::Green);
		ASSERT_TRUE(color(node<ThreeCycle2>(UNCHANGED)) == Color::Green);
		ASSERT_TRUE(color(node<ThreeCycle3>(UNCHANGED)) == Color::Green);
		ASSERT_TRUE(color(node<CycleParent>(UNCHANGED)) == Color::Green);

		// The input of TwoCycleA changed: TwoCycleB is red too, even though it does not use that
		// input directly, and so is the parent. The other cycle is not affected.
		ASSERT_TRUE(color(node<TwoCycleA>(CHANGED)) == Color::Red);
		ASSERT_TRUE(color(node<TwoCycleB>(CHANGED)) == Color::Red);
		ASSERT_TRUE(color(node<CycleParent>(CHANGED)) == Color::Red);
		ASSERT_TRUE(color(node<ThreeCycle1>(CHANGED)) == Color::Green);
		ASSERT_TRUE(color(node<ThreeCycle2>(CHANGED)) == Color::Green);
		ASSERT_TRUE(color(node<ThreeCycle3>(CHANGED)) == Color::Green);
	}
};

TESTER_COMMON_MAIN("/src/common/query_framework/tests/");
