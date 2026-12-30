// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <concurrent/base/collections/hash_map.hpp>
#include <concurrent/base/collections/queue.hpp>
#include <concurrent/utils/cache_line.hpp>
#include <concurrent/worker/worker.hpp>
#include <concurrent/worker/worker_manager.hpp>

#include <base/collections/optional.hpp>
#include <base/extend_cpp/strongly_typed_id.hpp>
#include <base/pointers/box.hpp>
#include <base/types/ints.hpp>

#include <query_framework/internal/query_graph/node_id.hpp>

#include <atomic>
#include <concepts>
#include <condition_variable>
#include <mutex>
#include <type_traits>
#include <utility>
#include <vector>

namespace query::internal {
	class TaskPool;

	/**
	 * @brief Status of a task in the TaskPool.
	 */
	enum class TaskStatus : uint8_t {
		// NotStarted,  ///< Currently if a task is not in the map, it is not started.
		InProgress,  ///< Task is currently being executed by a worker.
		Done,        ///< Task has completed execution.
	};

	/**
	 * @brief A task with an associated ID for tracking in the pool.
	 */
	struct Task final {
		NodeID                   id;
		concurrent::worker::Task work;

		template<typename F>
		requires(std::invocable<std::decay_t<F>&, concurrent::worker::WRef>)
		Task(NodeID id, F&& fn): id(id), work(std::forward<F>(fn)) {}
	};

	/**
	 * @brief Handle returned when scheduling tasks, allows waiting on completion.
	 */
	class TaskHandle final {
	public:
		explicit TaskHandle(TaskPool& pool, NodeID id): pool(pool), task_id(id) {}

		[[nodiscard]] NodeID getID() const { return task_id; }

		/**
		 * @brief Waits for the task, see TaskPool::await().
		 */
		template<std::invocable BeforeWait>
		void await(BeforeWait&& before_wait);

	private:
		TaskPool& pool;
		NodeID    task_id;
	};

	/**
	 * @brief Task pool scheduler that manages task distribution across workers.
	 * @note All public methods are thread-safe.
	 */
	class TaskPool final {
		using WRef = concurrent::worker::WRef;

	public:
		/**
		 * @brief Constructs a TaskPool.
		 * It uses the WorkerManager singleton to get the workers.
		 * @note No no_tasks_callback is registered here. Worker liveness relies on the
		 * invariant that every closure scheduled by the pool tail-calls onWorkerNoTasks.
		 */
		explicit TaskPool();

		~TaskPool();

		TaskPool(const TaskPool&)            = delete;
		TaskPool(TaskPool&&)                 = delete;
		TaskPool& operator=(const TaskPool&) = delete;
		TaskPool& operator=(TaskPool&&)      = delete;


		/**
		 * @brief Add the tasks to the pool.
		 */
		void addTask(Task&& tasks);

		/**
		 * @brief Query (execute) a task immediately.
		 *
		 * If the task is already being executed by another worker, this will
		 * wait for it to complete.
		 *
		 * @param task The task to execute.
		 * @param before_wait Called right before the calling thread blocks waiting for another
		 * worker, and only then. It may throw, and then nothing is waited for: QueryGraphHandler's
		 * beforeWait() throws QueryCycleException when the wait would close a cycle.
		 *
		 * @note Must be called from a worker thread.
		 */
		template<std::invocable BeforeWait>
		void query(const Task& task, BeforeWait&& before_wait) {
			if (tryExecuteTask(task)) return;
			std::forward<BeforeWait>(before_wait)();
			waitForTask(task.id);
		}

		/**
		 * @brief Schedule a task for later execution.
		 *
		 * Tasks are added to the pool and can be awaited using wait().
		 *
		 * @param task The task to schedule.
		 * @return TaskHandle for scheduled task.
		 *
		 * @note Must be called from a worker thread.
		 */
		TaskHandle schedule(Task&& task);

		/**
		 * @brief Wait for a task to complete.
		 *
		 * If the task is still in this worker's pool, this worker executes it.
		 *
		 * @param id The ID of the task to wait for.
		 * @param before_wait Called right before the calling thread blocks waiting for another
		 * worker, and only then. It may throw, and then nothing is waited for: QueryGraphHandler's
		 * beforeWait() throws QueryCycleException when the wait would close a cycle.
		 *
		 * @note Must be called from a worker thread.
		 */
		template<std::invocable BeforeWait>
		void await(NodeID id, BeforeWait&& before_wait) {
			if (tryAwaitWithoutWaiting(id)) return;
			std::forward<BeforeWait>(before_wait)();
			waitForTask(id);
		}

		/**
		 * @brief Check if a task is complete.
		 * @param id The task ID to check.
		 *
		 * @return True if the task is done, false otherwise.
		 */
		[[nodiscard]] bool isTaskDone(NodeID id) const;

		/**
		 * @brief Callback invoked when a worker has no tasks.
		 * Attempts to steal work from the pool and schedule it on the
		 * current worker.
		 */
		void onWorkerNoTasks();

		/**
		 * @brief Waits until some worker executed the task.
		 */
		void waitForTask(NodeID id);

		void invalidateTask(NodeID id);

	private:
		/**
		 * @brief Try to steal a task from the global pool.
		 * @return Optional Task if one was available.
		 */
		base::Optional<Task> tryStealFromGlobal();

		/**
		 * @brief Try to steal a task from another worker's pool.
		 * @param worker_ref The ID of the worker to steal from.
		 * @return Optional Task if one was available.
		 */
		base::Optional<Task> tryStealFromWorker(WRef worker_ref);

		/**
		 * @brief Same as above but only steals the task of the given ID by @param task_id.
		 */
		base::Optional<Task> tryStealFromWorker(WRef worker_ref, NodeID task_id);

		/**
		 * @brief Tries to execute the given task.
		 * If the task is already in progress or done, does nothing.
		 * If the task is not started, executes it.
		 * @param task The task to execute.
		 * @return True if the task has been completed by us or was already
		 * done in the middle of the function.
		 * Otherwise returns false.
		 *
		 * So if returns true we know for sure that the task is done,
		 * but if returns false then we don't know if the task is done or still in progress.
		 */
		bool tryExecuteTask(const Task& task);

		/**
		 * @brief The part of await() that does not block.
		 * @return True if the task is done: it was already completed, or this worker has executed
		 * it. False if the caller must wait for another worker.
		 */
		bool tryAwaitWithoutWaiting(NodeID id);

		/**
		 * @brief Add a task to a worker's local pool.
		 * @param worker_ref The worker ref.
		 * @param task The task to add.
		 */
		void addToWorkerPool(WRef worker_ref, Task&& task);

		/**
		 * @brief Add a task to the global pool.
		 * @param task The task to add.
		 */
		void addToGlobalPool(Task&& task);

		/**
		 * @brief Gets the reference of a free worker if available.
		 * There is a similar function in WorkerManager, but here we
		 * set the availability of the worker under our synchronization,
		 * avoiding the missed wake-up problem (a missed schedule in this case).
		 * @note This will set a worker as not free, so the caller should set it back to free if it
		 * fails to schedule a task on it.
		 * @return Optional reference to a free worker.
		 */
		base::Optional<WRef> getFreeWorker();

		/// Reference to the WorkerManager.
		concurrent::worker::WorkerManager& worker_manager;

		/// Number of workers.
		usize num_workers;

		/// Global task pool (shared among all workers).
		concurrent::ConQueue<Task> global_pool;

		/// Per-worker task pools.
		std::vector<concurrent::ConQueue<Task>> worker_pools;

		/// Map from TaskID to TaskStatus (concurrent, lock-free access).
		/// @TODO: #1988 hash map per query id? Or even stronger, lock free data structure.
		concurrent::ConHashMap<NodeID, TaskStatus> task_status_map;

		static constexpr usize TASK_SHARDS = 113;

		/**
		 * Mutex + condition variable for signaling task completion, one per shard.
		 * Each shard has its own cache line, so locking one shard does not invalidate the
		 * line of a neighbouring shard used by another core.
		 */
		struct alignas(concurrent::CACHE_LINE_SIZE) CompletionShard final {
			std::mutex              mutex;
			std::condition_variable cv;
		};

		std::array<CompletionShard, TASK_SHARDS> task_completion;

		/**
		 * Whether each worker is free (see getFreeWorkerUnlocked()). Each flag has its own cache
		 * line: getFreeWorker() scans all of them from every core.
		 */
		std::vector<concurrent::CacheLinePadded<std::atomic<bool>>> is_worker_free;
	};

	template<std::invocable BeforeWait>
	void TaskHandle::await(BeforeWait&& before_wait) {
		pool.await(task_id, std::forward<BeforeWait>(before_wait));
	}

}  // namespace concurrent
