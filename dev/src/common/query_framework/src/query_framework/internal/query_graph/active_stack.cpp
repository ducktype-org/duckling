// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "active_stack.hpp"

#include <concurrent/base/locks/atomic_flag_spinlock.hpp>

#include <base/except/exceptions.hpp>

#include <algorithm>
#include <mutex>

namespace query::internal {
	namespace {
		/**
		 * Stacks of all threads that have used one, for activeQueryCount(). A thread registers
		 * its stack once, on its first query, so the lock is not on any hot path.
		 */
		struct StackRegistry final {
			concurrent::AtomicFlagSpinlock lock;
			std::vector<Ref<ActiveStack>>  stacks;
		};

		/**
		 * Never destroyed: a worker thread can exit, and unregister its stack, after static
		 * destruction has started.
		 */
		StackRegistry& registry() {
			static auto* const instance = new StackRegistry();
			return *instance;
		}
	}

	ActiveStack::ActiveStack() {
		auto&            reg = registry();
		std::scoped_lock lock(reg.lock);
		reg.stacks.emplace_back(this);
	}

	ActiveStack::~ActiveStack() {
		auto&            reg = registry();
		std::scoped_lock lock(reg.lock);
		std::erase(reg.stacks, Ref(this));
	}

	ActiveStack& ActiveStack::current() {
		thread_local ActiveStack stack;
		return stack;
	}

	void ActiveStack::pushFrame(NodeID node, CRef<SharedBox<query::Context>> context) {
		CORE_ASSERT(
			stack_frames.empty() or stack_frames.back().callee == node,
			"A query started on a thread whose innermost query does not call it"
		);
		stack_frames.push_back(Frame{ .node = node, .context = context, .callee = {} });
		depth.store(stack_frames.size(), std::memory_order_relaxed);
	}

	void ActiveStack::popFrame(NodeID node) {
		CORE_ASSERT(
			not stack_frames.empty() and stack_frames.back().node == node,
			"Popping a query frame that is not the innermost one"
		);
		CORE_ASSERT(
			not stack_frames.back().in_active_graph,
			"Popping a query frame that is in the active graph"
		);
		stack_frames.pop_back();
		depth.store(stack_frames.size(), std::memory_order_relaxed);
	}

	ActiveStack::Frame& ActiveStack::top() {
		CORE_ASSERT(not stack_frames.empty(), "No query is running on this thread");
		return stack_frames.back();
	}

	u64 ActiveStack::activeQueryCount() {
		auto&            reg = registry();
		std::scoped_lock lock(reg.lock);
		u64              count = 0;
		for (const auto& stack: reg.stacks) count += stack->depth.load(std::memory_order_relaxed);
		return count;
	}
}
