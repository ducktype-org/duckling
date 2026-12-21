// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "node_id.hpp"

#include <concurrent/base/collections/hash_map.hpp>

#include <base/collections/optional.hpp>
#include <base/pointers/shared_box.hpp>

#include <query_framework/context/context_fd.hpp>

#include <memory>

namespace query::internal {
	/**
	 * Graph of the queries that wait for other queries, used to detect query cycles.
	 *
	 * Each node is a query being computed, and its edge points at the query it is waiting for.
	 * Nodes are added only when a thread is about to block on a query computed by another worker:
	 * then the thread puts the frames of its ActiveStack that are not here yet and checks for a
	 * cycle. A frame's node is removed when the query call of that frame ends. Cache hits and
	 * inline query calls do not touch this graph.
	 *
	 * @note Operations on this graph are thread safe, and can handle concurrent cycle detection.
	 *
	 * @note For now, this is a naive implementation performance-wise.
	 * In the future, if this will be noticeable, we might want to optimize it to for example only
	 * storing pointers to data in the proper query graph, for always lock-free operations.
	 */
	class ActiveGraph final {
	public:
		/**
		 * Helper struct representing a found query cycle.
		 * See cycleCheck() for more details.
		 */
		struct QueryCycle final {
			struct NodeCycleInfo final {
				NodeID                    node_id;
				SharedBox<query::Context> node_context_ref;
			};

			std::vector<NodeCycleInfo> cycle_nodes;
		};


	private:
		/**
		 * Helper struct representing data stored for each active node in the graph.
		 */
		struct ActiveData final {
			NodeID active_edge;

			SharedBox<query::Context> node_context_ref;

			// @TODO: #1886 we will also need to store key refs here (in type-erased way),
			// we might want to put in in multiple hash maps, as key operations will be
			// performed less often and will need less strict synchronization.
			// We might want to store Ref<void> – maybe we need custom base type?.
		};

		// We intentionally don't keep any non-sharded data here, like a separate atomic node
		// counter. Every query start/end would update such data from all workers, making them
		// contend for one cache line. In particular, size() is only used in assertions, so it is
		// computed from the map.
		concurrent::ConHashMap<NodeID, ActiveData> active_nodes;


	public:
		/**
		 * Adds a node, waiting for @p edge, to the active query graph.
		 * Panics if node is already present.
		 */
		void putNode(NodeID node_id, NodeID edge, SharedBox<query::Context> node_context_ref);

		/**
		 * Removes a node from the active query graph.
		 */
		void removeNode(NodeID node_id);

		/**
		 * @return Current size of the active graph.
		 * Note that this can be called concurrently with other operations,
		 * so the result might be immediately outdated.
		 * It should be treated as a good-enough approximation, or in assertions
		 * such as "size() == 0" to check for emptiness.
		 */
		u64 size() const;

		/**
		 * Walks the given node, until there is a cycle, or it can't walk no more.
		 * @return QueryCycle if a cycle was found AND the initial node was part of the cycle,
		 *         empty optional otherwise.
		 *
		 * @note This method uses Floyd's Tortoise and Hare algorithm to detect cycles.
		 *       It might seem not necessary, since we only detect cycles that node_id is part of,
		 *       but it is still needed to prevent infinite looping on actual cycles.
		 */
		base::Optional<QueryCycle> cycleCheck(const NodeID initial_node_id) const;
	};
}
