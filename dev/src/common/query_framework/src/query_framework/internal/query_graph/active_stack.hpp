// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "node_id.hpp"

#include <base/collections/optional.hpp>
#include <base/pointers/ref.hpp>
#include <base/pointers/shared_box.hpp>
#include <base/types/ints.hpp>

#include <query_framework/context/context_fd.hpp>

#include <atomic>
#include <span>
#include <vector>

namespace query::internal {
	/**
	 * The queries that the current thread is computing, outermost first.
	 *
	 * A worker computes a query inline when it calls one that nobody has started yet, so its
	 * stack is a chain of query calls: every frame below the top is waiting for the frame above
	 * it. Only the owning thread reads or writes the frames. This is what keeps cache hits and
	 * inline calls off the shared ActiveGraph: the frames are written into it only when the
	 * thread is about to block on a query computed by another worker (see
	 * Context::QueryGraphHandler).
	 *
	 * @note A worker never computes another task while it waits, so a task started from the
	 * task pool always starts on an empty stack. pushFrame() asserts this.
	 */
	class ActiveStack final {
	public:
		struct Frame final {
			NodeID node;

			/**
			 * The context of the query. It is owned by the query's entry function, which pops
			 * the frame before it returns.
			 */
			CRef<SharedBox<query::Context>> context;

			/**
			 * The query this frame is calling right now, set for the duration of a query or
			 * await call. It is this frame's edge in the ActiveGraph.
			 */
			base::Optional<NodeID> callee;
		};

		ActiveStack(const ActiveStack&)            = delete;
		ActiveStack(ActiveStack&&)                 = delete;
		ActiveStack& operator=(const ActiveStack&) = delete;
		ActiveStack& operator=(ActiveStack&&)      = delete;

		/**
		 * @return The stack of the calling thread.
		 */
		[[nodiscard]] static ActiveStack& current();

		/**
		 * @brief Pushes the frame of a query that this thread starts computing.
		 * Panics if the frame below does not call @p node.
		 */
		void pushFrame(NodeID node, CRef<SharedBox<query::Context>> context);

		/**
		 * @brief Pops the frame of the query that this thread finished computing.
		 * Panics if @p node is not the top frame.
		 */
		void popFrame(NodeID node);

		/**
		 * @return The frame of the innermost query this thread is computing.
		 * @note The stack must not be empty.
		 */
		[[nodiscard]] Frame& top();

		/**
		 * @return All frames, outermost first.
		 */
		[[nodiscard]] std::span<const Frame> frames() const { return stack_frames; }

		/**
		 * @return The number of queries that all threads are computing.
		 * The result might be immediately outdated; it is meant for assertions such as
		 * "no query is running".
		 */
		[[nodiscard]] static u64 activeQueryCount();

	private:
		ActiveStack();
		~ActiveStack();

		std::vector<Frame> stack_frames;

		/**
		 * The size of stack_frames, written only by the owning thread and read by
		 * activeQueryCount().
		 */
		std::atomic<u64> depth = 0;
	};
}
