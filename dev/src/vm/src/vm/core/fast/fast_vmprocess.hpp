// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "fast_vmthread.hpp"

#include <base/collections/object_pool.hpp>

#include <vm/api/data/thread_id.hpp>
#include <vm/core/fast/program/program.hpp>
#include <vm/core/process/ivmprocess.hpp>
#include <vm/loader/compiler/fast/fast_compiler.hpp>
#include <vm/loader/loader.hpp>
#include <vm/utils/vm_not_implemented.hpp>

namespace vm::fast {
	class FastVMProcess final: public IVMProcess {
	public:
		explicit FastVMProcess(PID pid);
		~FastVMProcess() override = default;

		Ref<IVMValue> createVMValue(code::valid_type::ValidTypeID type_id) override;

		Box<IVMValue> createOwnedVMValue(code::valid_type::ValidTypeID type_id) override;

		std::expected<api::Response, api::ApiError> doRequest(
			const api::RequestVariant& request
		) override;

		u64 getNextUninitializedGlobalId() const { return next_to_initialize_global_id; }

		void addInitializedGlobals(u64 count) { next_to_initialize_global_id += count; }

	private:
		std::expected<api::Response, api::LoadProgramError> loadProgram(
			const std::variant<std::vector<fs::File>, code::CodeCollection>& source
		) override;

		[[nodiscard]] std::expected<void, api::ApiError> validateRunArguments(
			const std::string& func_name, const RunArguments& run_arguments
		) const override;

		std::expected<api::Response, api::ApiError> runFunction(
			const std::string& func_name, const RunArguments& run_arguments
		) override;

		std::expected<api::Response, api::ApiError> runFunctionAwait(
			const std::string& func_name, const RunArguments& run_arguments
		) override;

		std::expected<api::Response, api::ApiError> join(api::ThreadID thread_id) override;

		std::expected<api::Response, api::ApiError> stop() override;


	protected:
		std::expected<api::Response, api::ApiError> mapFileLineToCodeCollectionPosition(
			const fs::File& file, usize line_number
		) override;

		std::expected<api::Response, api::ApiError> setBreakpoint(
			base::StrID function_name, usize instruction_index, bool enable
		) override;

		std::expected<api::Response, api::ApiError> deinitAndValidate() override;

		std::expected<void, api::ApiError> pauseVMThread(api::ThreadID thread_id) override;

		std::expected<void, api::ApiError> requestPauseOfVMThread(api::ThreadID thread_id) override;

		std::expected<void, api::ApiError> resumeVMThread(api::ThreadID thread_id) override;

		std::expected<void, api::ApiError> stepVMThread(api::ThreadID thread_id) override;

		std::expected<api::Response, api::ApiError> getVMThreadCurrentPosition(
			api::ThreadID thread_id, base::Optional<usize> frame_idx
		) override;

		std::expected<api::Response, api::ApiError> getNumberOfCurrentStackFrames(
			api::ThreadID thread_id
		) override;

		std::expected<api::Response, api::ApiError> getStackFrameData(
			api::ThreadID thread_id, u64 frame_index
		) override;

		void notifyVMThreadWaiters(api::ThreadID thread_id) override;

		void requestStopAllThreads() noexcept override;

		std::expected<api::Response, api::ApiError> waitForBreakpointAndReportPosition(
			api::ThreadID thread_id
		) override;

		std::expected<api::Response, api::ApiError> setExecutionConfig(
			const api::ExecutionConfig& config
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

		FastVMThread& getMainVMThread();

		base::Optional<Ref<FastVMThread>> getVMThreadByID(api::ThreadID thread_id);

	private:
		base::StableObjectPool<FastVMThread, api::ThreadID, false, true> vm_threads;

		u64 next_to_initialize_global_id = 0;

		std::mutex data_lock;

		loader::Loader                       loader;
		loader::compiler::fast::FastCompiler compiler{ *loader.getHighProgram() };

		exec::ExecFunctionCollection functions;
	};
}
