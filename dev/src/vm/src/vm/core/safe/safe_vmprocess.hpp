// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/collections/object_pool.hpp>
#include <base/collections/optional.hpp>
#include <base/pointers/box.hpp>

#include <vm/api/data/api_error.hpp>
#include <vm/api/data/request.hpp>
#include <vm/api/data/response.hpp>
#include <vm/api/data/status.hpp>
#include <vm/core/process/interface_types.hpp>
#include <vm/core/process/ivmprocess.hpp>
#include <vm/core/safe/concurrency/deadlock_detection.hpp>
#include <vm/core/safe/concurrency/gil.hpp>
#include <vm/core/safe/concurrency/synchronization_primitives.hpp>
#include <vm/core/safe/low_program/low_program.hpp>
#include <vm/core/safe/safe_vmthread.hpp>
#include <vm/core/safe/vmvalue/safe_vmvalue.hpp>
#include <vm/loader/compiler/safe/safe_compiler.hpp>
#include <vm/loader/loader.hpp>

#include <expected>
#include <shared_mutex>
#include <string>
#include <variant>
#include <vector>

namespace vm {

	/**
	 * @brief A "safe" implementation of the VMProcess interface.
	 *
	 * @note Only execution of the code is done in the separate thread,
	 * loading and parsing of the program is done in the caller's thread.
	 */
	class SafeVMProcess final: public IVMProcess {
		friend class SafeVMValue;
		friend class SafeVMValueRef;

	private:
		mutable std::shared_mutex api_lock;

		/**
		 * @brief A loader instance for this SafeVMProcess. Stores the high level and low level
		 * representation of the currently executed program. `loaded_program` references the low
		 * representation which exists in this class.
		 */
		loader::Loader loader{ &loader::compiler::safe::SafeCompiler::isRawExtCType };
		loader::compiler::safe::SafeCompiler compiler;

		/**
		 * @brief The program being executed by this process.
		 * Holds a constant and stable reference.
		 */
		CRef<low::ILowVMProgram> loaded_program;

		Memory memory;

		base::Optional<DeadlockDetector> deadlock_detector;
		GIL                              gil;
		SynchronizationPrimitives        synchronization_primitives;

		/**
		 * @brief Storage for all VMValues which belong to this process.
		 * @note Lifetime of these VMValues is controlled by this process. They will be destructed
		 * when process is deinitialized.
		 */
		std::vector<Box<SafeVMValue>> owned_vm_values;

		/**
		 * @brief Protects the thread pool which can be modified by `builtin_start_thread` and has
		 * to be serialized with it.
		 */
		mutable std::mutex threads_pool_mutex;
		/**
		 * @brief Pool of threads in this process.
		 * @note Thread with ID 0 is the main thread, it is created together with the process.
		 * Not recycling, because SafeVMThread is not move-constructible.
		 */
		base::StableObjectPool<SafeVMThread, api::ThreadID, false, true> vm_threads;
		/**
		 * @brief Every thread the user program started and never joined, over all runs of this
		 * process. Kept here because a rerun resets the thread states, and the final
		 * `deinitAndValidate` still has to report what the earlier runs left behind.
		 * @note Guarded by `threads_pool_mutex`.
		 */
		std::vector<api::response::UnjoinedThread> unjoined_program_threads;

		/**
		 * @brief Returns first thread in thread queue.
		 */
		SafeVMThread& getMainVMThread();

		/**
		 * @brief Returns thread by id and if id doesn't exist or it is equal 0
		 * then it returns main thread
		 */
		base::Optional<Ref<SafeVMThread>> getVMThreadByID(api::ThreadID thread_id);

		/**
		 * @brief Returns reference to either existing empty thread or
		 * creates new thread without worker and returns it
		 *
		 * @note Call with `threads_pool_mutex`.
		 */
		SafeVMThread& getEmptyThreadLocked();

		/**
		 * @brief Joins the exec thread of every VMThread. Every thread must already be non-active.
		 */
		void joinAllExecutionThreads();

		/**
		 * @brief Helper used by `runFunction` and `startNewThreadFromExecutionThread`. Takes no
		 * `api_lock`, only `threads_pool_mutex`.
		 *
		 * @param owner Who spawned/has to join the thread we're spawning.
		 */
		std::expected<api::Response, api::ApiError> spawnThread(
			IVMThread::ThreadOwner owner,
			const std::string&     func_name,
			const RunArguments&    run_arguments
		);

		std::expected<void, api::ApiError> assertProcessCanRespond();

		[[nodiscard]] std::expected<void, api::ApiError> validateRunArguments(
			const std::string& func_name, const RunArguments& run_arguments
		) const override;

		std::expected<api::Response, api::LoadProgramError> loadProgram(
			const std::variant<std::vector<fs::File>, code::CodeCollection>& source
		) override;

		std::expected<api::Response, api::ApiError> runFunction(
			const std::string& func_name, const RunArguments& run_arguments
		) override;

		std::expected<api::Response, api::ApiError> runFunctionAwait(
			const std::string& func_name, const RunArguments& run_arguments
		) override;

		std::expected<api::Response, api::ApiError> join(api::ThreadID thread_id) override;

		std::expected<api::Response, api::ApiError> stop() override;

		std::expected<api::Response, api::ApiError> deinitAndValidate() override;

		std::expected<void, api::ApiError> pauseVMThread(api::ThreadID thread_id) override;

		std::expected<void, api::ApiError> requestPauseOfVMThread(api::ThreadID thread_id) override;

		std::expected<void, api::ApiError> resumeVMThread(api::ThreadID thread_id) override;

		std::expected<void, api::ApiError> stepVMThread(api::ThreadID thread_id) override;

		std::expected<api::Response, api::ApiError> getVMThreadCurrentPosition(
			api::ThreadID thread_id, base::Optional<usize> frame_idx = {}
		) override;

		void notifyVMThreadWaiters(api::ThreadID thread_id) override;

		std::expected<api::Response, api::ApiError> waitForBreakpointAndReportPosition(
			api::ThreadID thread_id
		) override;

		std::expected<api::Response, api::ApiError> setExecutionConfig(
			const api::ExecutionConfig& config
		) override;

		std::expected<api::Response, api::ApiError> getNumberOfCurrentStackFrames(
			api::ThreadID thread_id
		) override;

		std::expected<api::Response, api::ApiError> getStackFrameData(
			api::ThreadID thread_id, u64 frame_index
		) override;

		std::expected<api::Response, api::ApiError> getTypeMetadata(
			const std::string& type_name
		) override;

		std::expected<api::Response, api::ApiError> getVMValueForType(
			const std::string& type_name
		) override;

		std::expected<api::Response, api::ApiError> freeVMValue(Ref<IVMValue> vm_value) override;

		[[nodiscard]] std::vector<api::ThreadID> getAllActiveThreadIDs() const override;

		[[nodiscard]] std::vector<api::ThreadID> unjoinedApiThreadIds() const override;

		void joinFinishedThreads() override;

		/**
		 * @brief A copy of `unjoined_program_threads`, taken under `threads_pool_mutex`.
		 */
		[[nodiscard]] std::vector<api::response::UnjoinedThread> unjoinedProgramThreads() const;

		void requestStopAllThreads() noexcept override;

		std::expected<api::Response, api::ApiError> setBreakpoint(
			base::StrID function_name, usize instruction_index, bool enable
		) override;

		std::expected<api::Response, api::ApiError> mapFileLineToCodeCollectionPosition(
			const fs::File& file, usize line_number
		) override;

		/**
		 * @brief Updates the memory for globals of this process after loading a program with new
		 * globals. Works in incremental way. Only supports adding new globals, not removing or
		 * changing existing ones.
		 *
		 * Should be called after loading a new globals.
		 * @param program The program with the new globals.
		 */
		void updateGlobalDataMemory(CRef<low::ILowVMProgram> program);

	public:
		SafeVMProcess(PID my_pid, bool enable_deadlock_detection = false, bool enable_jit = true);

		/**
		 * @brief Frees what the blocks still hold.
		 *
		 * @note A destructor body runs before any member is destroyed, so `vm_threads` is still
		 * alive here. The process is killed or deinitialized before it gets destroyed, so no exec
		 * thread is left running on the memory this frees - keep the members in this order.
		 */
		~SafeVMProcess() override;

		DeadlockDetector* getDeadlockDetector() {
			return deadlock_detector ? &*deadlock_detector : nullptr;
		}

		Memory& getMemory();

		/**
		 * @brief Spawns a thread running @p func_name, for `builtin_start_thread` only.
		 *
		 * @note Called from an exec thread, so it must NOT take `api_lock`. Look at the impl for
		 * more info.
		 */
		std::expected<api::ThreadID, api::ApiError> startNewThreadFromExecutionThread(
			const std::string& func_name
		);


		Ref<IVMValue> createVMValue(code::valid_type::ValidTypeID type_id) override;

		Box<IVMValue> createOwnedVMValue(code::valid_type::ValidTypeID type_id) override;

		/**
		 * @brief Creates an empty, process-owned SafeVMValue from safe type metadata.
		 * Safe-VM-internal counterpart of the interface factory.
		 */
		Ref<SafeVMValue> createVMValue(TypeCRef type);

		/**
		 * @brief Creates a process-owned SafeVMValue holding a copy of the local variable in
		 * `slot`, without giving the variable a block. Safe-VM-internal only.
		 */
		Ref<SafeVMValue> createVMValue(const LocalSlot& slot);

		/**
		 * @brief Creates an empty, caller-owned SafeVMValue from safe type metadata.
		 * Safe-VM-internal counterpart of the interface factory.
		 */
		Box<SafeVMValue> createOwnedVMValue(TypeCRef type);

		/**
		 * @brief Creates a caller-owned SafeVMValue holding a copy of the local variable in
		 * `slot`, without giving the variable a block. Safe-VM-internal only.
		 */
		Box<SafeVMValue> createOwnedVMValue(const LocalSlot& slot);

		CRef<low::ILowVMProgram> getLoadedProgram() const { return loaded_program; }

		/**
		 * @brief Maps a position in the low program to the function name, the instruction index in
		 * the loaded code and, when the code has debug info, the source position.
		 */
		[[nodiscard]] api::response::CodePosition mapToCodePosition(
			const low::LowCodePosition& low_position
		) const;

		/**
		 * @brief Maps a position in the low program to the index of its instruction in the loaded
		 * code, which is the index debug info uses.
		 * @return Nothing when the position cannot be mapped.
		 */
		[[nodiscard]] base::Optional<u64> mapToCodeCollectionIndex(
			const low::LowCodePosition& low_position
		) const;

		/**
		 * @brief Get the GIL of the process.
		 */
		GIL& getGIL();

		/**
		 * @brief Get the synchronization primitives of the process.
		 */
		SynchronizationPrimitives& getSynchronizationPrimitives();
	};

	/**
	 * @brief Shared wording for the function-argument-count mismatch error, used both when
	 * validating a Run request and as a hard check when building the start function.
	 */
	std::string argumentCountMismatchMessage(const low::LowFuncData& func, usize provided);
}
