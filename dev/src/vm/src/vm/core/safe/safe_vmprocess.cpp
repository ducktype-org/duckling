// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "safe_vmprocess.hpp"

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/pointers/box.hpp>
#include <base/str/str_utils.hpp>

#include <logger/logger.hpp>

#include <vm/api/data/api_error.hpp>
#include <vm/api/data/request.hpp>
#include <vm/api/data/response.hpp>
#include <vm/api/data/status.hpp>
#include <vm/core/process/process_state.hpp>
#include <vm/core/safe/exceptions.hpp>
#include <vm/core/safe/low_program/instruction.hpp>
#include <vm/core/safe/low_program/low_program.hpp>
#include <vm/core/safe/memory/local_slot_block.hpp>
#include <vm/core/safe/safe_vmthread.hpp>
#include <vm/core/safe/vmvalue/safe_vmvalue.hpp>
#include <vm/core/safe/vmvalue/safe_vmvalueref.hpp>
#include <vm/core/thread/kill_process_exception.hpp>
#include <vm/core/thread/thread_state.hpp>
#include <vm/loader/loader.hpp>
#include <vm/loader/logger.hpp>

#include <algorithm>
#include <expected>
#include <iostream>
#include <mutex>
#include <ranges>
#include <shared_mutex>
#include <sstream>
#include <variant>

namespace vm {
	namespace ps = process_state;
	namespace ts = thread_state;

	Memory& SafeVMProcess::getMemory() { return memory; }

	std::string argumentCountMismatchMessage(const low::LowFuncData& func, usize provided) {
		return base::strConcat(
			"Function '",
			func.name.str(),
			"' expects ",
			func.parameters.size(),
			" arguments, but ",
			provided,
			" were provided."
		);
	}

	std::expected<api::Response, api::LoadProgramError> SafeVMProcess::loadProgram(
		const std::variant<std::vector<fs::File>, code::CodeCollection>& source
	) {
		std::unique_lock                          lock(api_lock);
		std::expected<void, loader::LoaderLogger> code_result = [&] {
			variant_match(source) {
				variant_case(std::vector<fs::File>, files) {
					return loader.loadAndValidate(files, execution_config);
				}
				variant_case(code::CodeCollection, code) {
					return loader.loadAndValidate(code, execution_config);
				}
			}
			CORE_UNREACHABLE();
		}();

		if (code_result.has_value()) {
			// Exec threads never take api_lock; the GIL is what excludes them. recompile()
			// grows LowVMProgram::functions (a std::vector-backed map), which moves every
			// LowFuncData — and with it every CRef<LowFuncData> held by running frames
			// (frame->current_function) and every jit_data reference in the entrypoint
			// opfuns — so it must run under the GIL.
			GIL::ScopedLock gil_lock(gil);
			compiler.recompile();
			updateGlobalDataMemory(loaded_program);
			return api::Response(api::response::Empty());
		} else {
			std::stringstream ss;
			code_result.error().dump(ss);
			return std::unexpected(api::LoadProgramError{ ss.str() });
		}
	}

	std::expected<void, api::ApiError> SafeVMProcess::validateRunArguments(
		const std::string& func_name, const RunArguments& run_arguments
	) const {
		// Doesn't modify, just reads.
		std::shared_lock lock(api_lock);

		const auto refuse = [](std::string why) {
			return std::unexpected(api::ApiError{ api::RunError{ std::move(why) } });
		};

		const auto& maybe_func = loaded_program->getFunctions().atMaybe(base::StrID(func_name));
		if (!maybe_func.has_value())
			return refuse(base::strConcat("Called function '", func_name, "' does not exist."));

		// Only function arguments need validation.
		if (not v_matches(run_arguments, FunctionRunArguments)) return {};

		const auto& func      = *maybe_func.value();
		const auto& func_args = v_get(run_arguments, FunctionRunArguments);

		if (func_args.size() != func.parameters.size())
			return refuse(argumentCountMismatchMessage(func, func_args.size()));

		for (const auto& [i, arg_value]: std::views::zip(std::views::iota(0u), func_args)) {
			if (arg_value->getPID() != getPID())
				return refuse(
					base::strConcat("VMValue for argument ", i, " comes from a different process")
				);

			if (dynamic_cast<const SafeVMValue*>(&*arg_value) == nullptr)
				return refuse(
					base::strConcat(
						"VMValue for argument ",
						i,
						" is invalid: it does not belong to the safe VM implementation"
					)
				);

			// Safe TypeIDs are asserted (in the type builder) to be numerically equal to
			// ValidTypeIDs, so the interface-level type ID can be compared with the safe one.
			const auto& arg_type = func.parameters[i];
			if (arg_value->getTypeID() != code::valid_type::ValidTypeID(arg_type->getID().asInt()))
				return refuse(
					base::strConcat(
						"Type mismatch for argument ",
						i,
						" of function '",
						func.name.str(),
						"': expected ",
						arg_type->getName().str(),
						", got ",
						arg_value->getType()->getName().str()
					)
				);
		}
		return {};
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::runFunction(
		const std::string& func_name, const RunArguments& run_arguments
	) {
		std::unique_lock lock(api_lock);
		return spawnThread(IVMThread::ThreadOwner::API, func_name, run_arguments);
	}

	std::expected<api::ThreadID, api::ApiError> SafeVMProcess::startNewThreadFromExecutionThread(
		const std::string& func_name
	) {
		// On purpose without `api_lock`. This runs on the exec_thread as part of bytecode
		// execution, and `stepVMThread`/`stop`/`pauseVMThread` hold `api_lock`. Taking it here
		// again would deadlocks when stepping onto `call_builtinfunc builtin_start_thread`.
		if (v_matches(getProcessState(), ps::Stopping))
			return std::unexpected(
				api::ApiError{
					api::StateError{ "Cannot start a thread while the process is stopping" } }
			);

		return spawnThread(IVMThread::ThreadOwner::Program, func_name, {})
		    .transform([](const api::Response& response) { return v_get(response, api::ThreadID); });
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::spawnThread(
		const IVMThread::ThreadOwner owner,
		const std::string&           func_name,
		const RunArguments&          run_arguments
	) {
		std::lock_guard lock(threads_pool_mutex);

		SafeVMThread& thread = getEmptyThreadLocked();
		thread.setThreadCtx(func_name);
		// Overwrite the previous owner if we recycle the thread.
		thread.setOwner(owner);

		if (!thread.spawnThreadAndRun(func_name, run_arguments)) {
			thread.setThreadCtx("");
			return std::unexpected(
				api::ApiError{ api::RunError{ "Failed to spawn thread for function: " + func_name } }
			);
		}
		return api::Response(thread.getThreadID());
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::runFunctionAwait(
		const std::string& func_name, const RunArguments& run_arguments
	) {
		std::unique_lock lock(api_lock);

		SafeVMThread& main = getMainVMThread();
		main.setThreadCtx(func_name);
		if (!main.runNoSpawn(func_name, run_arguments)) {
			main.setThreadCtx("");
			return std::unexpected(
				api::ApiError{ api::RunError{ "Main thread is already executing: " + func_name } }
			);
		}

		variant_match(getProcessState()) {
			variant_case(ps::Completed, completed) { return api::Response{ completed.exit_value }; }
			variant_case(ps::Panicked, panicked) {
				return std::unexpected(api::Panicked{ panicked.err });
			}
			variant_default {
				return std::unexpected(api::OtherError("Execution did not complete"));
			}
		}
		CORE_UNREACHABLE();
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::join(api::ThreadID thread_id) {
		auto opt_thread = getVMThreadByID(thread_id);
		if (!opt_thread)
			return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });
		return opt_thread.value()->join();
	}

	void SafeVMProcess::notifyVMThreadWaiters(api::ThreadID thread_id) {
		auto opt_thread = getVMThreadByID(thread_id);
		if (opt_thread) opt_thread.value()->notifyWaiters();
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::stop() {
		// Destroying threads down races the memory-touching endpoints, thus the lock.
		std::unique_lock global_lock(api_lock);
		// First raise the process stop flag.
		(void) state_manager.requestStop();
		// Send a Stop request to all threads.
		requestStopAllThreads();
		// Wait for all threads to stop (or `NotStarted`)
		(void) waitForProcessState([](const ProcessState& s) { return !ps::isExecuting(s); });

		joinAllExecutionThreads();
		return api::Response(api::response::Empty());
	}

	void SafeVMProcess::joinAllExecutionThreads() {
		// `joinExecutionThread` blocks until the exec thread exits, and an exec thread that has
		// not exited yet can still take the `threads_pool_mutex` during panic etc. causing a
		// deadlock. Thus we iterate over a copy to not hold `threads_pool_mutex`.
		std::vector<Ref<SafeVMThread>> threads;
		{
			std::lock_guard lock(threads_pool_mutex);
			for (auto& thread: vm_threads) threads.emplace_back(&thread);
		}

		for (auto thread: threads) thread->joinExecutionThread();
	}

	void SafeVMProcess::requestStopAllThreads() noexcept {
		std::lock_guard lock(threads_pool_mutex);
		for (auto& thread: vm_threads) thread.requestStop();
	}

	std::expected<void, api::ApiError> SafeVMProcess::assertProcessCanRespond() {
		if (!ps::canRespond(getProcessState()))
			return std::unexpected(
				api::ApiError{
					api::OtherError{ "Cannot do memory request while program is running" } }
			);

		return {};
	}

	Ref<IVMValue> SafeVMProcess::createVMValue(code::valid_type::ValidTypeID type_id) {
		// Safe TypeIDs are asserted (in the type builder) to be numerically equal to ValidTypeIDs.
		return createVMValue(loaded_program->getTypes().at(TypeID(type_id.asInt())));
	}

	Box<IVMValue> SafeVMProcess::createOwnedVMValue(code::valid_type::ValidTypeID type_id) {
		return createOwnedVMValue(loaded_program->getTypes().at(TypeID(type_id.asInt())));
	}

	Ref<SafeVMValue> SafeVMProcess::createVMValue(TypeCRef type) {
		auto value              = Box<SafeVMValue>::fromPointer(new SafeVMValue(*this, type));
		value->owned_by_process = true;
		owned_vm_values.emplace_back(std::move(value));
		return owned_vm_values.back().refMut();
	}

	Ref<SafeVMValue> SafeVMProcess::createVMValue(const LocalSlot& slot) {
		auto value = createVMValue(TypeCRef(slot.type));
		value->importFromSlot(slot);
		return value;
	}

	Box<SafeVMValue> SafeVMProcess::createOwnedVMValue(TypeCRef type) {
		return Box<SafeVMValue>::fromPointer(new SafeVMValue(*this, type));
	}

	Box<SafeVMValue> SafeVMProcess::createOwnedVMValue(const LocalSlot& slot) {
		auto value = createOwnedVMValue(TypeCRef(slot.type));
		value->importFromSlot(slot);
		return value;
	}

	SafeVMProcess::SafeVMProcess(
		const PID my_pid, bool enable_deadlock_detection, [[maybe_unused]] bool enable_jit
	):
		  IVMProcess(my_pid),
		  compiler(*loader.getHighProgram(), enable_jit),
		  loaded_program(compiler.getLowProgram()) {
		if (enable_deadlock_detection) deadlock_detector.emplace();
		vm_threads.add(*this);
	}

	SafeVMProcess::~SafeVMProcess() {
		// A destructor is `noexcept`, and `freeAllocatedBlockData` runs a virtual `deallocate` per
		// block, so anything escaping it would terminate the process.
		try {
			memory.freeAllocatedBlockData();
		} catch (const std::exception& e) {
			std::cerr << "Failed to free the block data of process " << my_pid << ": " << e.what()
			          << "\n";
		} catch (...) {
			std::cerr << "Failed to free the block data of process " << my_pid
			          << ": unknown error\n";
		}
	}

	SafeVMThread& SafeVMProcess::getMainVMThread() {
		std::lock_guard lock(threads_pool_mutex);
		return *vm_threads.get(api::MAIN_THREAD_ID);
	}

	base::Optional<Ref<SafeVMThread>> SafeVMProcess::getVMThreadByID(api::ThreadID thread_id) {
		std::lock_guard lock(threads_pool_mutex);
		return vm_threads.maybeGet(thread_id);
	}

	SafeVMThread& SafeVMProcess::getEmptyThreadLocked() {
		for (auto& thread: vm_threads) {
			// Thread may only be reused if it never started or was joined.
			if (v_matches(thread.getThreadState(), ts::NotStarted, ts::Joined)) return thread;
		}
		return *vm_threads.get(vm_threads.add(*this));
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::deinitAndValidate() {
		// Join all Program-spawned threads if it's needed.
		// Done before taking `api_lock`, since a thread winding down may still need it.
		joinFinishedThreads();
		const std::vector<api::response::UnjoinedThread> unjoined_by_program
		    = unjoinedProgramThreads();

		const auto validation_result = [&](const bool memory_valid) {
			return api::response::ValidationResult{ .memory_valid = memory_valid,
			                                        .unjoined_program_threads
				                                    = unjoined_by_program };
		};

		std::unique_lock lock(api_lock);
		try {
			getMainVMThread().execGlobalDestructors();

			for (const auto& vm_value: owned_vm_values) vm_value->freeData();

			memory.deinitGlobals();
		} catch (const exceptions::VMFoundMemoryLeakException&) {
			return validation_result(false);
		} catch (const KillProcessException& e) {
			return std::unexpected(
				api::ApiError{ api::Panicked{
					base::strConcat("A global destructor was interrupted: ", e.what()) } }
			);
		} catch (const exceptions::VMRuntimeException& e) {
			return std::unexpected(
				api::ApiError{ api::Panicked{
					base::strConcat("The process could not be deinitialized: ", e.what()) } }
			);
		}
		return validation_result(memory.validateMemoryState());
	}

	std::expected<void, api::ApiError> SafeVMProcess::requestPauseOfVMThread(
		api::ThreadID thread_id
	) {
		std::unique_lock lock(api_lock);
		auto             opt_thread = getVMThreadByID(thread_id);
		if (!opt_thread)
			return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });

		if (auto requested = opt_thread.value()->requestPause(); !requested.has_value())
			return std::unexpected(api::ApiError{ api::PauseError{ requested.error() } });
		return {};
	}

	std::expected<void, api::ApiError> SafeVMProcess::pauseVMThread(api::ThreadID thread_id) {
		// API reads cannot happen while the thread is changing state.
		std::unique_lock lock(api_lock);
		auto             opt_thread = getVMThreadByID(thread_id);
		if (!opt_thread)
			return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });
		auto thread = opt_thread.value();

		if (auto requested = thread->requestPause(); !requested.has_value())
			return std::unexpected(api::ApiError{ api::PauseError{ requested.error() } });
		// Unlock before we block on the pause, so an incoming `stop` request can be received.
		lock.unlock();

		if (auto paused = thread->awaitPause(); !paused.has_value())
			return std::unexpected(api::ApiError{ api::PauseError{ paused.error() } });
		return {};
	}

	std::expected<void, api::ApiError> SafeVMProcess::resumeVMThread(api::ThreadID thread_id) {
		// API reads cannot happen while the thread is changing run state.
		std::unique_lock lock(api_lock);
		auto             opt_thread = getVMThreadByID(thread_id);
		if (!opt_thread)
			return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });
		auto response = opt_thread.value()->resume();
		if (!response)
			return std::unexpected(api::ApiError{ api::ResumeError{ response.error() } });
		return {};
	}

	std::expected<void, api::ApiError> SafeVMProcess::stepVMThread(api::ThreadID thread_id) {
		// Stepping actually executes bytecode, which mutates process memory. It must not
		// run concurrently with other memory-touching endpoints.
		std::unique_lock lock(api_lock);

		// Try to obtain thread
		auto opt_thread = getVMThreadByID(thread_id);
		if (!opt_thread)
			return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });
		auto thread = opt_thread.value();

		// Try to obtain low position
		auto maybe_lp = thread->getCurrentPosition();
		if (!maybe_lp) return std::unexpected(maybe_lp.error());
		auto low_position = maybe_lp.value();

		auto function = low_position.function;
		auto mapping  = function->instruction_mapping;

		// Default instruction range to step over is the whole function, in case we fail to obtain
		// high position
		low::LowFuncData::InstructionRange instr_range = {
			.begin = 0,
			.end   = std::numeric_limits<usize>::max(),
		};

		// Try to obtain high position and optimize instruction range to step over
		auto maybe_hp = compiler.mapLowVMProgramPositionToCodeCollectionPosition(low_position);
		if (maybe_hp) instr_range = mapping[maybe_hp->instruction_index];

		// We do one step, then we go until we're outside the exclusive range (begin, end).
		// Naive approach "while (in range [begin, end)) { microstep(); }" would fail on instruction
		// jumping to itself.

		auto in_exclusive_range = [=](const low::LowCodePosition& pos) {
			return pos.function == function && instr_range.begin < pos.instruction_index
			    && pos.instruction_index < instr_range.end;
		};

		do {
			auto response = thread->step();
			if (!response)
				return std::unexpected(api::ApiError{ api::OtherError{ response.error() } });

			// `getCurrentPosition` only works in `Paused` state, so if this step ended the
			// execution we return early.
			if (ts::isTerminal(thread->getThreadState())) return {};

			auto maybe_new_lp = thread->getCurrentPosition();
			if (!maybe_new_lp) return std::unexpected(maybe_new_lp.error());
			low_position = maybe_new_lp.value();
		} while (in_exclusive_range(low_position));

		return {};
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::getVMThreadCurrentPosition(
		api::ThreadID thread_id, base::Optional<usize> frame_idx
	) {
		std::shared_lock lock(api_lock);

		// Try to obtain thread
		auto opt_thread = getVMThreadByID(thread_id);
		if (!opt_thread) return std::unexpected(api::OtherError{ "Thread not found" });
		auto thread = opt_thread.value();

		// Try to obtain low position
		auto maybe_lp = thread->getCurrentPosition(frame_idx);
		if (!maybe_lp) return std::unexpected(maybe_lp.error());
		return mapToCodePosition(maybe_lp.value());
	}

	base::Optional<u64> SafeVMProcess::mapToCodeCollectionIndex(
		const low::LowCodePosition& low_position
	) const {
		auto high_position = compiler.mapLowVMProgramPositionToCodeCollectionPosition(low_position);
		if (!high_position) return {};
		return high_position->instruction_index;
	}

	api::response::CodePosition SafeVMProcess::mapToCodePosition(
		const low::LowCodePosition& low_position
	) const {
		api::response::CodePosition code_position = {
			.function_name   = low_position.function->name,
			.instr_number    = 0,
			.source_position = std::nullopt,
		};

		// Try to obtain high position
		auto maybe_hp = compiler.mapLowVMProgramPositionToCodeCollectionPosition(low_position);
		if (!maybe_hp) return code_position;
		auto high_position = maybe_hp.value();

		code_position.instr_number = high_position.instruction_index;

		// Try to obtain source position
		auto maybe_sp = loader.mapCodeCollectionPositionToFilePosition(high_position);
		if (!maybe_sp) return code_position;
		auto source_position = maybe_sp.value();

		code_position.source_position = source_position;

		return code_position;
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::waitForBreakpointAndReportPosition(
		api::ThreadID thread_id
	) {
		if (!getVMThreadByID(thread_id))
			return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });

		const ts::ThreadState state
		    = state_manager.waitForThreadState(thread_id, [](const ts::ThreadState& s) {
				  return v_matches(s, ts::Paused) || ts::isTerminal(s);
			  });

		if (!v_matches(state, ts::Paused))
			return std::unexpected(
				api::ApiError{ api::StateError{ base::strConcat(
					"Thread ", thread_id.asInt(), " reached a terminal state instead of a breakpoint"
				) } }
			);

		return getVMThreadCurrentPosition(thread_id);
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::setExecutionConfig(
		const api::ExecutionConfig& config
	) {
		std::unique_lock lock(api_lock);
		this->execution_config = config;
		return api::Response(api::response::Empty());
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::getNumberOfCurrentStackFrames(
		api::ThreadID thread_id
	) {
		std::shared_lock lock(api_lock);
		match_optional(assertProcessCanRespond()) {
			opt_err(error) return std::unexpected(error);
			opt_some() {
				auto opt_thread = getVMThreadByID(thread_id);
				if (!opt_thread)
					return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });
				u64 frames = opt_thread.value()->getNumberOfCurrentStackFrames();
				return api::Response(
					api::response::NumberOfCurrentStackFrames{ .number_of_stack_frames = frames }
				);
			}
		}
		CORE_UNREACHABLE();
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::getStackFrameData(
		api::ThreadID thread_id, u64 frame_index
	) {
		// Inspecting a variable that was initialized without a block creates one, so this must be
		// guarded against every other memory-touching endpoint.
		std::unique_lock lock(api_lock);
		match_optional(assertProcessCanRespond()) {
			opt_err(error) return std::unexpected(error);
			opt_some() {
				auto opt_thread = getVMThreadByID(thread_id);
				if (!opt_thread)
					return std::unexpected(api::ApiError{ api::OtherError{ "Thread not found" } });
				auto thread        = opt_thread.value();
				auto maybe_low_pos = thread->getCurrentPosition(frame_index);
				if (!maybe_low_pos) return std::unexpected(maybe_low_pos.error());
				const low::LowCodePosition low_pos = maybe_low_pos.value();

				Frame& frame = thread->getStackFrame(frame_index);

				const u64 slot_count = base::safeIntConv<u64>(
					frame.local_slot_stack_end - frame.local_slot_stack_base
				);

				std::vector<api::response::StackFrameData::FrameVar> frame_vars;
				for (u64 slot_index = 0; slot_index < slot_count; slot_index++) {
					LocalSlot& slot = frame.local_slot_stack_base[slot_index];

					// Variables are initialized without a block, and a value can only be read
					// through one, so it is created here exactly as the executor does.
					Ref<Block> block = slot.block != nullptr ? Ref(slot.block)
					                                         : createLocalSlotBlock(slot, memory);

					frame_vars.push_back(
						api::response::StackFrameData::FrameVar{
							.offset = base::safeIntConv<u64>(slot.data - frame.local_stack),
							.name   = std::nullopt,
							.type   = std::nullopt,
							.value  = SafeVMValueRef::makeShared(
								*this, memory.getBlockType(block), Pointer(block, 0)
							),
						}
					);
				}

				if_opt_some(
					compiler.mapLowVMProgramPositionToCodeCollectionPosition(low_pos), high_pos
				) {
					auto func_opt
					    = loader.getHighProgram()->functions().atMaybe(high_pos.function_name);
					CORE_ASSERT(func_opt, "We mapped low position to high, high-func should exist");
					auto  func_ref    = *func_opt;
					auto  stack_state = func_ref->stack_states.at(high_pos.instruction_index);
					auto& ls_db       = func_ref->local_stack;

					using namespace std::views;
					for (auto&& [block_idx, frame_var]: zip(iota(0u), frame_vars)) {
						frame_var.name = ls_db.getName(stack_state, block_idx);
						frame_var.type = ls_db.getTypeName(stack_state, block_idx);
						CORE_ASSERT(frame_var.type, "we should have a type of a variable on stack");
						CORE_ASSERT(frame_var.name, "we should have a name of a variable on stack");
					}
				}

				return api::Response(
					api::response::StackFrameData{ .function_name = frame.current_function->name,
					                               .frame_vars    = frame_vars }
				);
			}
		}
		CORE_UNREACHABLE();
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::getTypeMetadata(
		const std::string& type_name
	) {
		std::shared_lock lock(api_lock);
		match_optional(assertProcessCanRespond()) {
			opt_err(error) return std::unexpected(error);
			opt_some() {
				auto res = loaded_program->getTypes().atMaybe(base::StrID(type_name.c_str()));
				match_optional(res) {
					opt_some(value) { return api::response::Type{ value }; }
					opt_none {
						return std::unexpected(api::ApiError{ api::OtherError{ "Type not found" } });
					}
				}
			}
		}
		CORE_UNREACHABLE();
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::getVMValueForType(
		const std::string& type_name
	) {
		// Constructing VMValue allocates a block in memory, so it must be guarded against every
		// other memory-touching endpoint.
		std::unique_lock lock(api_lock);
		match_optional(assertProcessCanRespond()) {
			opt_err(error) return std::unexpected(error);
			opt_some() {
				auto maybe_type
				    = loaded_program->getTypes().atMaybe(base::StrID(type_name.c_str()));
				match_optional(maybe_type) {
					opt_some(type) {
						auto vm_value = createOwnedVMValue(type);
						return api::response::VMValue{ std::move(vm_value) };
					}
					opt_none {
						return std::unexpected(api::ApiError{ api::OtherError{ "Type not found" } });
					}
				}
			}
		}
		CORE_UNREACHABLE();
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::freeVMValue(Ref<IVMValue> vm_value) {
		// Freeing a VMValue deallocates its block in memory, so it must be synchronized against
		// every other memory-touching endpoint.
		std::unique_lock lock(api_lock);
		match_optional(assertProcessCanRespond()) {
			opt_err(error) return std::unexpected(error);
			opt_some() {
				auto* safe_value = dynamic_cast<SafeVMValue*>(vm_value.get());
				if (safe_value == nullptr)
					return std::unexpected(
						api::ApiError{ api::OtherError{ "VMValue is not a SafeVMValue" } }
					);

				if (safe_value->my_process.get() != this)
					return std::unexpected(
						api::ApiError{ api::OtherError{ "VMValue comes from a different process" } }
					);

				// The VMValue is owned by the process, not the user, so we can't just free it.
				if (safe_value->owned_by_process)
					return std::unexpected(
						api::ApiError{ api::OtherError{ "VMValue is owned by the process" } }
					);

				if (safe_value->pointer.isNull())
					return std::unexpected(
						api::ApiError{ api::OtherError{ "VMValue was already freed" } }
					);

				safe_value->freeData();
				return api::Response(api::response::Empty());
			}
		}
		CORE_UNREACHABLE();
	}

	std::vector<api::ThreadID> SafeVMProcess::unjoinedApiThreadIds() const {
		std::lock_guard            lock(threads_pool_mutex);
		std::vector<api::ThreadID> ids;
		for (const auto& thread: vm_threads) {
			if (thread.getOwner() != IVMThread::ThreadOwner::API) continue;
			const ts::ThreadState state = thread.getThreadState();
			if (ts::hasStarted(state) && !ts::isJoined(state)) ids.push_back(thread.getThreadID());
		}
		return ids;
	}

	void SafeVMProcess::joinFinishedThreads() {
		const auto to_strid = [](const std::string& thread_ctx) -> base::Optional<base::StrID> {
			if (thread_ctx.empty()) return std::nullopt;
			return base::StrID(thread_ctx);
		};

		{
			std::lock_guard lock(threads_pool_mutex);
			// A thread the program started and never joined is a bug in that program, but not one
			// the API caller can do anything about, so it is reported instead of refusing the
			// request. The function it ran is what a reader can act on, the ID alone is a slot
			// number which the next run reuses.
			for (const auto& thread: vm_threads) {
				if (thread.getOwner() != IVMThread::ThreadOwner::Program) continue;
				const ts::ThreadState state = thread.getThreadState();
				if (!ts::hasStarted(state) || ts::isJoined(state)) continue;

				unjoined_program_threads.push_back(
					api::response::UnjoinedThread{
						.function_name = to_strid(thread.getThreadCtx()),
						.thread_id     = thread.getThreadID(),
						.run_number    = run_number,
					}
				);
				CORE_DEV_LOG(
					DVM,
					"Run ",
					run_number,
					" started `",
					thread.getThreadCtx(),
					"` on VMThread ",
					thread.getThreadID().asInt(),
					" and never joined it.\n"
				);
			}
		}
		joinAllExecutionThreads();
	}

	std::vector<api::response::UnjoinedThread> SafeVMProcess::unjoinedProgramThreads() const {
		std::lock_guard lock(threads_pool_mutex);
		return unjoined_program_threads;
	}

	std::vector<api::ThreadID> SafeVMProcess::getAllActiveThreadIDs() const {
		std::lock_guard            lock(threads_pool_mutex);
		std::vector<api::ThreadID> thread_ids;
		for (const auto& thread: vm_threads)
			if (ts::isActive(thread.getThreadState())) thread_ids.push_back(thread.getThreadID());
		return thread_ids;
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::setBreakpoint(
		base::StrID function_name, usize instruction_index, bool enable
	) {
		// @TODO: #3585 In JIT builds this can clobber or incorrectly restore the
		// jitFuncEntrypoint/jitLoopEntrypoint opcodes patched in by the compiler: disabling a
		// breakpoint restores the opcode from the original program, losing the JIT entrypoint.
		std::unique_lock lock(api_lock);
		auto response = compiler.setBreakpoint(function_name, instruction_index, enable);
		if (!response) return std::unexpected(api::OtherError{ response.error() });

		return api::response::Empty{};
	}

	std::expected<api::Response, api::ApiError> SafeVMProcess::mapFileLineToCodeCollectionPosition(
		const fs::File& file, usize line_number
	) {
		std::shared_lock lock(api_lock);

		auto maybe_position = loader.mapFileLineToCodeCollectionPosition(file, line_number);
		if (!maybe_position)
			return std::unexpected(
				api::ApiError{ api::OtherError{ "No instruction at given position" } }
			);
		auto position = maybe_position.value();

		auto source_position = loader.mapCodeCollectionPositionToFilePosition(position).value();

		return api::response::CodePosition{
			.function_name   = position.function_name,
			.instr_number    = position.instruction_index,
			.source_position = source_position,
		};
	}

	void SafeVMProcess::updateGlobalDataMemory(CRef<low::ILowVMProgram> program) {
		using namespace std::ranges;
		auto global_buffer_config = program->getGlobalBufferConfig();
		auto global_indices       = program->getGlobals()
		                          | views::transform(&low::LowGlobalData::global_block_idx)
		                          | to<std::vector>();
		auto global_offsets       = program->getGlobals()
		                          | views::transform(&low::LowGlobalData::global_buffer_offset)
		                          | to<std::vector>();
		auto global_types = program->getGlobals() | views::transform(&low::LowGlobalData::type)
		                  | to<std::vector>();

		auto new_global_buffer_pointers = memory.initializeNewGlobalBlocks(
			Memory::GlobalBlocksConfig{
				.global_data_offsets    = std::move(global_offsets),
				.global_blocks_idxs     = std::move(global_indices),
				.global_types           = std::move(global_types),
				.total_global_data_size = global_buffer_config.buffer_size,
				.global_count           = global_buffer_config.global_count,
			}
		);

		std::lock_guard lock(threads_pool_mutex);
		for (auto& thread: vm_threads)
			thread.updateGlobalDataBufferPointers(new_global_buffer_pointers);
	}

	GIL& SafeVMProcess::getGIL() { return gil; }

	SynchronizationPrimitives& SafeVMProcess::getSynchronizationPrimitives() {
		return synchronization_primitives;
	}

}
