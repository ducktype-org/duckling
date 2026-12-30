// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "active_graph.hpp"

#include <utility>

namespace query::internal {

	void ActiveGraph::putNode(
		NodeID node_id, NodeID edge, SharedBox<query::Context> node_context_ref
	) {
		active_nodes.put(
			node_id,
			{
				.active_edge      = edge,
				.node_context_ref = std::move(node_context_ref),
			}
		);
	}

	void ActiveGraph::removeNode(NodeID node_id) {
		auto was_removed = active_nodes.erase(node_id);

		if (!was_removed) CORE_PANIC("Removing non-existing node from active graph");
	}

	u64 ActiveGraph::size() const { return active_nodes.size(); }

	base::Optional<ActiveGraph::QueryCycle> ActiveGraph::cycleCheck(
		const NodeID initial_node_id
	) const {
		/***********************************************************\
		| Cycle detection algorithm: Floyd's Tortoise and Hare.     |
		\***********************************************************/

		// Walks a single edge in the active graph.
		// Reads only the edge under the shard lock: copying the whole ActiveData would also copy
		// its SharedBox<Context> (atomic refcount increment + decrement) on every step.
		auto walk = [this](NodeID node_id) -> base::Optional<NodeID> {
			base::Optional<NodeID> edge;
			active_nodes.maybeCallOn(node_id, [&edge](CRef<ActiveData> data) {
				edge = data->active_edge;
			});
			return edge;
		};

		auto double_walk = [walk](NodeID walk_zero) -> base::Optional<NodeID> {
			auto walk_one = walk(walk_zero);
			if (walk_one.empty()) return {};
			return walk(walk_one.value());
		};

		base::Optional<NodeID> current_node_slow = initial_node_id;
		base::Optional<NodeID> current_node_fast = initial_node_id;

		while (true) {
			current_node_slow = walk(current_node_slow.value());
			if (current_node_slow.empty()) return {};

			current_node_fast = double_walk(current_node_fast.value());
			if (current_node_fast.empty()) return {};

			if (current_node_slow.value() == current_node_fast.value()) break;
		}

		/****************************************************\
		| Now, we have found a cycle. We reconstruct it.     |
		\****************************************************/

		// Note that IT MIGHT SEEM that due to the assumptions on the active graph usage,
		// the found cycle cannot change while we reconstruct it,
		// as no node can be removed from the graph until the query it waits for is computed.
		//
		// This is almost true.
		// There is however a case, where two or more workers enter here concurrently and find the
		// same cycle. Then one of them reconstructs the cycle and return first, and queries on the
		// cycle might continue their execution and remove nodes and edges from the cycle, while the
		// other worker is still reconstructing it.
		//
		// For this reason we must check, while reconstructing the cycle, for any non existing
		// nodes, and if we find any, we must return an empty result, as we cannot reconstruct the
		// cycle. It still keeps the system in a correct state, as the cycle is guaranteed to be
		// correctly reconstructed by at least one worker AND a node on a cycle can be removed only
		// after the cycle is marked in all Context::is_cyclic_node.

		std::vector<QueryCycle::NodeCycleInfo> cycle_nodes;
		bool                                   is_the_initial_node_on_the_cycle = false;

		// current_node_slow is guaranteed to be on the cycle, as it is the meeting point of slow
		// and fast pointers.
		const NodeID cycle_start = current_node_slow.value();

		NodeID current_node = cycle_start;

		while (true) {
			if (current_node == initial_node_id) is_the_initial_node_on_the_cycle = true;

			auto node_data = active_nodes.atMaybeCopy(current_node);

			if (node_data.empty()) {
				// This is the case described in the comment above, where we cannot reconstruct the
				// cycle.
				return {};
			}

			cycle_nodes.push_back(
				QueryCycle::NodeCycleInfo{ .node_id          = current_node,
				                           .node_context_ref = node_data.value().node_context_ref }
			);

			current_node = node_data.value().active_edge;

			if (current_node == cycle_start) break;
		}

		if (!is_the_initial_node_on_the_cycle) return {};

		return QueryCycle{ .cycle_nodes = std::move(cycle_nodes) };
	}
}
