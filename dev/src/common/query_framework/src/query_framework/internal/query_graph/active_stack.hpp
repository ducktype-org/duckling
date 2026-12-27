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
	 * inline calls off the shared ActiveGraph: a frame is written into it only when the thread is
	 * about to block on a query computed by another worker, and stays there until the query call
	 * of that frame ends (see Context::QueryGraphHandler).
	 *
	 * @note A worker never computes another task while it waits, so a task started from the
	 * task pool always starts on an empty stack. pushFrame() asserts this.
	 */
	class ActiveStack final {
	public:
		struct Frame final {
			NodeID node;

			/**
			 * The context of the query, owned by a local SharedBox in the query's entry
			 * function. The entry function holds the frame in a FrameScope declared after that
			 * SharedBox, so the frame is popped before the context is destroyed, on return and
			 * on an exception alike.
			 *
			 * This is a reference rather than a SharedBox so that pushing and popping a frame
			 * does not touch an atomic reference count on every inline query call. A context
			 * is shared with other threads only when beforeWait() puts the frame into the
			 * ActiveGraph, which then keeps its own SharedBox.
			 */
			CRef<SharedBox<query::Context>> context;

			/**
			 * The query this frame is calling right now, set for the duration of a query or
			 * await call. The ActiveGraph does not read it: when this thread is about to block,
			 * beforeWait() copies it into the graph as the frame's edge.
			 */
			base::Optional<NodeID> callee;

			/**
			 * Whether the frame is in the ActiveGraph. The frames in the graph are always a
			 * prefix of the stack: a wait puts every frame that is not there yet, and a frame
			 * is removed when its query call ends, which is after every call above it ended.
			 */
			bool in_active_graph = false;
		};

		ActiveStack(const ActiveStack&)            = delete;
		ActiveStack(ActiveStack&&)                 = delete;
		ActiveStack& operator=(const ActiveStack&) = delete;
		ActiveStack& operator=(ActiveStack&&)      = delete;

		/**
		 * The frame of a query that this thread computes, on the stack for the lifetime of this
		 * object: pushed by the constructor, popped by the destructor.
		 *
		 * The constructor panics if the frame below does not call @p node; the destructor panics
		 * if the frame is not the top one or is still in the ActiveGraph.
		 */
		class FrameScope final {
		public:
			FrameScope(NodeID node, CRef<SharedBox<query::Context>> context):
				  stack(current()),
				  node(node) {
				stack.pushFrame(node, context);
			}

			~FrameScope() { stack.popFrame(node); }

			FrameScope(const FrameScope&)            = delete;
			FrameScope(FrameScope&&)                 = delete;
			FrameScope& operator=(const FrameScope&) = delete;
			FrameScope& operator=(FrameScope&&)      = delete;

		private:
			ActiveStack& stack;
			NodeID       node;
		};

		/**
		 * @return The stack of the calling thread.
		 */
		[[nodiscard]] static ActiveStack& current();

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
		 * @return All frames, outermost first.
		 */
		[[nodiscard]] std::span<Frame> frames() { return stack_frames; }

		/**
		 * @return The number of queries that all threads are computing.
		 * The result might be immediately outdated; it is meant for assertions such as
		 * "no query is running".
		 */
		[[nodiscard]] static u64 activeQueryCount();

	private:
		ActiveStack();
		~ActiveStack();

		void pushFrame(NodeID node, CRef<SharedBox<query::Context>> context);
		void popFrame(NodeID node);

		std::vector<Frame> stack_frames;

		/**
		 * The size of stack_frames, written only by the owning thread and read by
		 * activeQueryCount().
		 */
		std::atomic<u64> depth = 0;
	};
}
