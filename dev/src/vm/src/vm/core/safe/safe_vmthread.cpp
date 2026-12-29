// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "safe_vmthread.hpp"

#include "opcode_functions/opcodes_functions.hpp"
#include "opcode_functions/opcodes_functions_utils.hpp"

#include <base/collections/optional.hpp>
#include <base/config/target_info.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/defer.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/misc/int_conv.hpp>
#include <base/str/str_utils.hpp>
#include <base/types/ints.hpp>

#include <diagnostic/source_position.hpp>
#include <filesystem/file_path.hpp>
#include <logger/logger.hpp>
#include <string_id/string_id.hpp>
#include <token_source/source.hpp>

#include <vm/api/data/function_source_info.hpp>
#include <vm/api/data/response.hpp>
#include <vm/api/data/stack_trace.hpp>
#include <vm/api/data/status.hpp>
#include <vm/core/safe/concurrency/gil.hpp>
#include <vm/core/safe/exceptions.hpp>
#include <vm/core/safe/low_program/cfg/cf_graph.hpp>
#include <vm/core/safe/low_program/low_program.hpp>
#include <vm/core/safe/low_program/opcodes.hpp>
#include <vm/core/safe/memory/local_slot_block.hpp>
#include <vm/core/safe/memory/pointer.hpp>
#include <vm/core/safe/safe_vmprocess.hpp>
#include <vm/core/safe/type_metadata/definitions.hpp>
#include <vm/core/safe/type_metadata/type.hpp>
#include <vm/core/safe/vmvalue/safe_vmvalue.hpp>
#include <vm/core/thread/thread_state.hpp>
#include <vm/module_flags/module_flags.hpp>
#include <vm/utils/interpret.hpp>

#include <algorithm>
#include <ranges>
#include <string>
#include <vector>

namespace vm {
	namespace ts = thread_state;
	namespace te = thread_event;

#define MAKE_BYTECODE_INSTRUCTION(OPCODE_NAME, ARG_0, ARG_1) \
	makeLowInstruction(low::MicroOpcode::OPCODE_NAME, ARG_0, ARG_1)

	SafeVMThread::SafeVMThread(api::ThreadID thread_id, SafeVMProcess& process):
		  IVMThread(thread_id, process),
		  runtime_data(
			  process.getMemory().initializeFrameStack(), process.getMemory().getGlobalDataMemory()
		  ),
		  safe_process(process),
		  process_memory(process.getMemory()),
		  process_program(process.getLoadedProgram()) {}

	/**
	 * @brief Tail call written function that handles the execution pause request.
	 * @details Assumes that the instruction in the frame is to be executed before AND after running
	 * this function.
	 */
	RETURN_TYPE OpFuns::handle_execution_break(OPFUN_ARGS) {
		{
			save_execution_state(instr, local_stack, frame, thread);

			// The debugger does not stop in VM code called by an external C function; a pause
			// waits until it returns.
			if (thread.externc_native_calls_depth == 0 || thread.isTerminateRequested())
				thread.breakActiveExecution();

			// Restore current registers and flow, because
			// they could be changed when doing "step by step" execution.
			frame       = thread.runtime_data.frame_stack_current;
			instr       = frame->instr;
			local_stack = frame->local_stack;
		}
		OPFUN_CONT(0);
	}

	/**
	 * @brief Saves all current execution state in thread memory.
	 *
	 * The opcodes functions in tail call mode passes some state values in the registers
	 * (in the function arguments). This functions saves them from the registers to the
	 * current frame.
	 */
	RETURN_TYPE OpFuns::save_execution_state(OPFUN_ARGS) {
		{
			// Save current registers and flow.
			frame->instr                            = instr;
			frame->local_stack                      = local_stack;
			thread.runtime_data.frame_stack_current = frame;
		}
	}

	low::MicroOpcode SafeVMThread::getCurrentOpcode() const {
		const Frame*           frame  = runtime_data.frame_stack_current;
		const low::MicroOpcode opcode = getInstructionOpcode(*frame->instr);
		switch (opcode) {
		case low::MicroOpcode::breakpoint:
#ifdef ENABLE_JIT
			[[fallthrough]];
		case low::MicroOpcode::jitFuncEntrypoint:
			[[fallthrough]];
		case low::MicroOpcode::jitLoopEntrypoint:
#endif
		{
			auto&      micro_func     = *frame->current_function;
			const auto low_instr_idx  = static_cast<usize>(frame->instr - micro_func.bc.data());
			const auto original_instr = micro_func.orig_bc[low_instr_idx];

			return getInstructionOpcode(original_instr);
		}
		default:
			return opcode;
		}
	}

	bool SafeVMThread::isAtExecutionEnd() const {
		return getCurrentOpcode() == low::MicroOpcode::exit;
	}

	/**
	 * @brief Main debug function that executes one step of the program.
	 */
	void SafeVMThread::executeOneStep() {
		Frame* frame       = runtime_data.frame_stack_current;
		auto*  instr       = frame->instr;
		byte*  local_stack = frame->local_stack;

		const low::MicroOpcode opcode = getCurrentOpcode();

		// Execute the instruction by calling the debug opcode function.
		OpFuns::DEBUG_OPFUNS.at(std::to_underlying(opcode))(instr, local_stack, frame, *this);

		OpFuns::save_execution_state(instr, local_stack, frame, *this);
	}

	/**
	 * @brief Creates a dynamically generated (meaning it's generated at the moment of a program
	 * invocation) start function for a specified function. For now, mainly used by the REPL mode.
	 *
	 * @note For more detailed explanation go to `createProgramStartFunction`.
	 */
	low::LowFuncData SafeVMThread::createStartFunctionFor(
		const low::LowFuncData& func, const FunctionRunArguments& func_args
	) const {
		if (func_args.size() != func.parameters.size()) {
			throw exceptions::VMRuntimeException(
				argumentCountMismatchMessage(func, func_args.size())
			);
		}

		low::LowFuncData start_function{ .name = base::StrID("vm_start_function"),
		                                 .id   = START_FUNCTION_ID,
#ifdef ENABLE_JIT
		                                 // This is okay because we never JIT the start function.
		                                 .jit_func_entrypoint_offset = 0,
#endif
		                                 .bc               = {},
		                                 .orig_bc          = {},
		                                 .local_stack_size = 0,
		                                 .local_slot_count
			                             = func.result_types.size() + func.parameters.size(),
		                                 .arg_size            = 0,
		                                 .ret_size            = func.ret_size,
		                                 .parameters          = {},
		                                 .result_types        = func.result_types,
		                                 .instruction_mapping = {} };

		const u64 called_function_id = process_program->getFunctions().idOf(func.name).value();

		// Byte offset of the next variable initialized on the start function's local stack.
		u64 stack_offset = 0;

		for (const auto& res: func.result_types) {
			// Initialize an exit code/return value spot. In case of non-void functions the
			// exit_code is the return value of the function. Void functions always return with the
			// exit_code = 0.
			start_function.bc.push_back(MAKE_BYTECODE_INSTRUCTION(
				init_off_type, stack_offset, safeReadObjectBytes<u64>(res)
			));
			stack_offset += res->getSize().asInt();
		}

		start_function.local_stack_size += func.ret_size;

		// Argument validity was already checked when validating the API call.
		for (const auto& [i, arg_value]: std::views::enumerate(func_args)) {
			const auto& arg_type = func.parameters[static_cast<u64>(i)];

			start_function.bc.push_back(MAKE_BYTECODE_INSTRUCTION(
				initFromVMValue_imm_off,
				std::bit_cast<u64>(dynamic_cast<const SafeVMValue*>(&*arg_value)),
				stack_offset
			));
			stack_offset += arg_type->getSize().asInt();
			start_function.local_stack_size += arg_type->getSize().asInt();
			start_function.parameters.push_back(arg_type);
			start_function.arg_size += arg_type->getSize().asInt();
		}

		start_function.bc.insert(
			start_function.bc.end(),
			{
				MAKE_BYTECODE_INSTRUCTION(stepGil, 0, 0),  // We need to acquire GIL
				// The start function's whole local stack is the space shared with the callee,
				// so the callee's local stack starts at the very same address.
				MAKE_BYTECODE_INSTRUCTION(call_func_off, called_function_id, 0),
				// @note: Only one block is left on the stack in this place, so there is no need
				// for any deinits. It's being deinitialized by the thread after obtaining the
				// return value/exit_code.
				MAKE_BYTECODE_INSTRUCTION(exit, 0, 0),
			}
		);
		start_function.orig_bc = start_function.bc;

		return start_function;
	}

	/**
	 * @brief Creates a dynamically generated (meaning it's generated at the moment of a program
	 * invocation) start function for a program.
	 *
	 * Just like in libc, the start function pushes the program arguments on to the stack and
	 * performs the call to main. After the main returns, it deinitializes the argv memory and
	 * exits, leaving one block on the block stack, which contains the return value of the program.
	 *
	 * @note This is done in VMThread, since it depends on the arguments passed during the call
	 * which may vary from call to call and creating a generic start function using builders in the
	 * loading phase is not possible. This also results in the need to create the function in the
	 * micro-bytecode right away.
	 */
	low::LowFuncData SafeVMThread::createProgramStartFunction(
		const low::LowFuncData& func, const ProgramRunArguments& args
	) const {
		// Types
		// @note: All the following are guaranteed to exist or their existence was checked
		// during code loading.

		auto        main_return_type = func.result_types;
		const auto& types            = process_program->getTypes();
		auto        argv_type        = types.at(base::StrID("argv"));
		auto        argv_ptr_type    = types.at(base::StrID("ptr_argv"));
		auto        i64_type         = types.at(base::StrID("i64"));
		auto        str_type         = types.at(base::StrID("string"));
		auto        str_ptr_type     = types.at(base::StrID("ptr_string"));
		auto        byte_type        = types.at(base::StrID("byte"));

		low::LowFuncData start_function{ .name = base::StrID("vm_start_function"),
		                                 .id   = START_FUNCTION_ID,
#ifdef ENABLE_JIT
		                                 // This is okay because we never JIT the start function.
		                                 .jit_func_entrypoint_offset = 0,
#endif
		                                 .bc                  = {},
		                                 .orig_bc             = {},
		                                 .local_stack_size    = 72,
		                                 .local_slot_count    = 7,
		                                 .arg_size            = 0,
		                                 .ret_size            = func.ret_size,
		                                 .parameters          = {},
		                                 .result_types        = func.result_types,
		                                 .instruction_mapping = {} };

		// TypeIDs to pass to opcodes.
		u64 argv_type_arg     = safeReadObjectBytes<u64>(argv_type);
		u64 argv_ptr_type_arg = safeReadObjectBytes<u64>(argv_ptr_type);
		u64 i64_type_arg      = safeReadObjectBytes<u64>(i64_type);
		u64 str_type_arg      = safeReadObjectBytes<u64>(str_type);
		u64 str_ptr_type_arg  = safeReadObjectBytes<u64>(str_ptr_type);
		u64 byte_type_arg     = safeReadObjectBytes<u64>(byte_type);
		// The validator makes `main` return `i32`. Another entry function may return a wider value,
		// and a void one keeps an `i64` slot. Every width fits the 8-byte slots below.
		const auto ret_type      = main_return_type.empty() ? i64_type : main_return_type.front();
		u64        ret_type_arg  = safeReadObjectBytes<u64>(ret_type);
		const bool ret_is_32_bit = ret_type->getSize().asInt() == sizeof(i32);
		const u64  argc_off      = 40 + ret_type->getSize().asInt();  // [40, argc_off) main ret_val
		const u64  argv_off      = argc_off + sizeof(i64);

		const u64  called_function_id = process_program->getFunctions().idOf(func.name).value();
		const bool main_has_args      = !func.parameters.empty();

		// Initialize the needed data first - argc and argv dynamic table.
		// Note that `argv` and `argc` are always initialized even if `main` takes no arguments.
		// This is for the offsets to not get changed when generating the start function.
		start_function.bc.insert(
			start_function.bc.end(),
			{
				// Program return value has `main`'s return type.
				MAKE_BYTECODE_INSTRUCTION(
					init_off_type, 0, ret_type_arg
				),  // stack [0, 8), block idx 0 program ret_val
				MAKE_BYTECODE_INSTRUCTION(
					init_off_type, 8, argv_ptr_type_arg
				),  // stack [8, 24) block idx 1 *argv_internal
				MAKE_BYTECODE_INSTRUCTION(
					init_off_type, 24, i64_type_arg
				),  // stack  [24, 32) block idx 2 argc_internal
				MAKE_BYTECODE_INSTRUCTION(
					init_off_type, 32, i64_type_arg
				),  // stack [32, 40) block idx 3 ix
				MAKE_BYTECODE_INSTRUCTION(
					mov_p64_imm, 24, args.size()
				),  // argc_internal := args.size()
				MAKE_BYTECODE_INSTRUCTION(
					dynTableReAlloc_pptr_type, 8, argv_type_arg
				),  // alloc *argv_internal
				MAKE_BYTECODE_INSTRUCTION(ext_p64, 24, 0),
			}
		);

		// Now fill in the argv table.
		if (main_has_args) {
			for (const auto& [argv_index, arg]:
			     std::views::zip(std::ranges::views::iota(0u), args)) {
				start_function.bc.insert(
					start_function.bc.end(),
					{
						MAKE_BYTECODE_INSTRUCTION(
							init_off_type, 40, str_ptr_type_arg
						),  // stack [40, 56) block idx 4 ptr_tmp_store
						MAKE_BYTECODE_INSTRUCTION(
							init_off_type, 56, byte_type_arg
						),  // stack [56, 57) block idx 5 char_tmp_store
						MAKE_BYTECODE_INSTRUCTION(
							mov_p64_imm, 24, arg.size() + 1
						),  // argc_internal := arg.size() + 1 (for the \0 character)
						MAKE_BYTECODE_INSTRUCTION(
							dynTableReAlloc_pptr_type, 40, str_type_arg
						),                                              // alloc ptr_tmp_store
						MAKE_BYTECODE_INSTRUCTION(ext_p64, 24, 0),
						MAKE_BYTECODE_INSTRUCTION(mov_p64_imm, 32, 0),  // ix := 0
					}
				);
				for (auto c: arg) {
					start_function.bc.insert(
						start_function.bc.end(),
						{ MAKE_BYTECODE_INSTRUCTION(
							  mov_p8_imm, 56, static_cast<u64>(c)
						  ),  // char_tmp_store := c
						  MAKE_BYTECODE_INSTRUCTION(
							  anyArrayStore_pptr_bany, 40, 5
						  ),  // ptr_tmp_store[ix] := char_tmp_store
						  MAKE_BYTECODE_INSTRUCTION(ext_p64_type, 32, byte_type_arg),
						  MAKE_BYTECODE_INSTRUCTION(add_p64_imm, 32, 1) }
					);
				}
				start_function.bc.insert(
					start_function.bc.end(),
					{
						// At this point ix == arg.size().
						MAKE_BYTECODE_INSTRUCTION(mov_p8_imm, 56, 0),  // char_tmp_store := \0
						MAKE_BYTECODE_INSTRUCTION(
							anyArrayStore_pptr_bany, 40, 5
						),  // ptr_tmp_store[ix] := char_tmp_store
						MAKE_BYTECODE_INSTRUCTION(ext_p64_type, 32, byte_type_arg),
						MAKE_BYTECODE_INSTRUCTION(mov_p64_imm, 32, argv_index),  // ix := argv_index
						MAKE_BYTECODE_INSTRUCTION(
							anyArrayStore_pptr_bany, 8, 4
						),  // argv_internal[ix] := ptr_tmp_store
						MAKE_BYTECODE_INSTRUCTION(ext_p64_type, 32, str_ptr_type_arg),
						MAKE_BYTECODE_INSTRUCTION(deinit, 0, 0),      // deinit char_tmp_store
						MAKE_BYTECODE_INSTRUCTION(deinitDtor, 0, 0),  // deinit ptr_tmp_store
					}
				);
			}
		}


		// Now actually prepare to call 'main'.
		start_function.bc.push_back(
			MAKE_BYTECODE_INSTRUCTION(init_off_type, 40, ret_type_arg)  // main ret_val
		);

		// Pass the command line arguments only if main signature specifies it.
		if (main_has_args) {
			start_function.bc.insert(
				start_function.bc.end(),
				{
					// `main`'s parameters follow its return value without padding.
					MAKE_BYTECODE_INSTRUCTION(init_off_type, argc_off, i64_type_arg),       // argc
					MAKE_BYTECODE_INSTRUCTION(init_off_type, argv_off, argv_ptr_type_arg),  // *argv
					MAKE_BYTECODE_INSTRUCTION(
						mov_p64_imm, argc_off, args.size()
					),                                                      // argc := args.size()
					MAKE_BYTECODE_INSTRUCTION(mov_pptr_pptr, argv_off, 8),  // argv := argv_internal
				}
			);
		}

		start_function.bc.insert(
			start_function.bc.end(),
			{
				MAKE_BYTECODE_INSTRUCTION(stepGil, 0, 0),  // We need to acquire GIL
				// `main`'s frame begins at its return value, which the layout above puts at 40.
				MAKE_BYTECODE_INSTRUCTION(call_func_off, called_function_id, 40),  // call main
				ret_is_32_bit
					? MAKE_BYTECODE_INSTRUCTION(mov_p32_p32, 0, 40)
					: MAKE_BYTECODE_INSTRUCTION(mov_p64_p64, 0, 40),  // ret_val := main_ret_val
				MAKE_BYTECODE_INSTRUCTION(mov_p64_imm, 32, 0),        // ix := 0
				MAKE_BYTECODE_INSTRUCTION(
					init_off_type, 48, str_ptr_type_arg
				),  // [48, 64) ptr_tmp_store
			}
		);

		// After 'main' returned, free all the allocated strings in the argv table.
		for ([[maybe_unused]] const auto& arg: args) {
			start_function.bc.insert(
				start_function.bc.end(),
				{
					MAKE_BYTECODE_INSTRUCTION(
						anyArrayLoad_bany_pptr, 5, 8
					),  // ptr_tmp_store := argv_internal[ix]
					MAKE_BYTECODE_INSTRUCTION(ext_p64_type, 32, str_ptr_type_arg),
					MAKE_BYTECODE_INSTRUCTION(
						free_pptr_type, 48, str_type_arg
					),                                              // free ptr_tmp_store
					MAKE_BYTECODE_INSTRUCTION(add_p64_imm, 32, 1),  // ++ix
				}
			);
		}

		// Lastly, free all the data allocated by the start function.
		start_function.bc.insert(
			start_function.bc.end(),
			{
				MAKE_BYTECODE_INSTRUCTION(free_pptr_type, 8, argv_type_arg),  // free *argv_internal
				MAKE_BYTECODE_INSTRUCTION(deinitDtor, 0, 0),  // deinit ptr_tmp_store
				MAKE_BYTECODE_INSTRUCTION(deinit, 0, 0),      // deinit main_ret_val
				MAKE_BYTECODE_INSTRUCTION(deinit, 0, 0),      // deinit ix
				MAKE_BYTECODE_INSTRUCTION(deinit, 0, 0),      // deinit argc_internal
				MAKE_BYTECODE_INSTRUCTION(deinitDtor, 0, 0),  // deinit *argv_internal
				// At this point only the start function return value (which is the program exit
				// code) remains on the stack.
				MAKE_BYTECODE_INSTRUCTION(exit, 0, 0),
			}
		);

		start_function.orig_bc = start_function.bc;

		return start_function;
	}

	SafeVMThread::ScopedGilGuard::ScopedGilGuard(SafeVMThread& t): thread(t) {
		thread.acquireGil();
	}

	SafeVMThread::ScopedGilGuard::~ScopedGilGuard() {
		if (thread.has_gil) thread.releaseGil();
	}

	SafeVMThread::ScopedBlockingWait::ScopedBlockingWait(SafeVMThread& t): thread(t) {
		thread.reportAsSleeping();
		thread.releaseGilIfHeld();
	}

	SafeVMThread::ScopedBlockingWait::~ScopedBlockingWait() {
		thread.acquireGilIfNotHeld();
		thread.reportAsRunning();
	}

#if BASE_TARGET_COMPILER_CLANG
// @TODO: #2582 suppress code deduplication in Clang
#elif BASE_TARGET_COMPILER_GCC
	#pragma GCC push_options
	#pragma GCC optimize("-fno-crossjumping")
#endif
	// NOLINTBEGIN(cppcoreguidelines-avoid-goto)
	// NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index)
	void runInterpreter(
		const MicroInstruction* instr, byte*& local_stack, Frame*& frame, SafeVMThread& thread
	) {
#ifdef USE_TAIL_CALLS
		return instr->tc_opfun(instr, local_stack, frame, thread);

#elifdef USE_SWITCH_CASE
		while (true) {
			switch (static_cast<low::MicroOpcode>(instr->nontc_opcode)) {
	#define HANDLE_MICRO_INSTR(opcode_name)                                                         \
	case low::MicroOpcode::opcode_name: {                                                           \
		vm::OpFuns::op_##opcode_name(instr, local_stack, frame, thread);                            \
		if constexpr (::vm::ENABLE_VM_DETAIL_LOGGING)                                               \
			CORE_DEV_LOG(                                                                           \
				DVMDetails, "opcode, ", #opcode_name, ", ", thread.getThreadID().asInt(), ";\n"     \
			);                                                                                      \
		if constexpr (constexpr std::string_view opcode_str = #opcode_name; opcode_str == "exit") { \
			goto End;                                                                               \
		} else {                                                                                    \
			break;                                                                                  \
		}                                                                                           \
	}
	#include <vm/core/safe/low_program/micro_instruction_definitions.def.hpp>
	#undef HANDLE_MICRO_INSTR

			default: {
				CORE_PANIC("Unknown operator: ", u64(instr->nontc_opcode));
			}
			}
		}
	End:
#endif
	}

	// NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
	// NOLINTEND(cppcoreguidelines-avoid-goto)

#if BASE_TARGET_COMPILER_CLANG
// @TODO: #2582 suppress code deduplication in Clang
#elif BASE_TARGET_COMPILER_GCC
	#pragma GCC pop_options
#endif

	std::vector<Ref<SafeVMValue>> SafeVMThread::executeFunction(
		const low::LowFuncData& start_function, const low::LowFuncData& func
	) {
		ScopedGilGuard gil_guard(*this);

		// Frame of the called function.
		Frame* frame          = runtime_data.frame_stack_current;
		Frame* orig_frame_ptr = frame;
		Frame  orig_frame_cpy = *runtime_data.frame_stack_current;
		byte*  local_stack    = frame->local_stack;
		if (local_stack == nullptr) local_stack = runtime_data.local_stack_base;
		auto orig_slot_stack_size
		    = usize(frame->local_slot_stack_end - frame->local_slot_stack_base);

		frame->current_function      = &start_function;
		frame->local_slot_stack_base = runtime_data.slot_stack_base;
		frame->local_slot_stack_end  = runtime_data.slot_stack_base;

		const auto* instr = start_function.bc.data();

		// Make sure the frame will be moved back after the interpreter runs. Even if it throws a
		// `KillProcessException` so the state stays valid.
		defer({
			*orig_frame_ptr                  = orig_frame_cpy;
			runtime_data.frame_stack_current = orig_frame_ptr;
		});

		try {
			runInterpreter(instr, local_stack, frame, *this);
		} catch (exceptions::VMRuntimeException& e) {
			e.setVMStackTrace(getVMStackTrace(orig_frame_ptr));
			resetFramesAbove(orig_frame_ptr);
			throw;
		} catch (...) {
			resetFramesAbove(orig_frame_ptr);
			throw;
		}

		CORE_ASSERT(
			frame == orig_frame_ptr,
			"After executing function we have to return to original place in call stack"
		);
		// @note: The return value is the only slot left on the slot stack.
		CORE_ASSERT(
			frame->local_slot_stack_end - frame->local_slot_stack_base
		        >= orig_slot_stack_size + func.result_types.size(),
			"After function execution, there should be enough slots on the stack to retrieve "
			"result."
		);

		// Copy the exit values
		exit_value_storage = { std::vector<Ref<SafeVMValue>>{} };
		for (u64 idx = 0; idx < func.result_types.size(); idx++) {
			exit_value_storage.value().emplace_back(
				safe_process.createVMValue(frame->local_slot_stack_base[orig_slot_stack_size + idx])
			);
		}

		// Free the remaining data on the stack. The start functions emit their own
		// instructions, so they can leave locals live above the return values; asserting that
		// nothing is left deadlocks `vm_sc_threads_test`.
		for (usize idx = orig_slot_stack_size;
		     idx < usize(frame->local_slot_stack_end - frame->local_slot_stack_base);
		     idx++)
			releaseLocalSlot(frame->local_slot_stack_base[idx], process_memory);

		return exit_value_storage.value();
	}

	// executeFunction end

	api::StackTrace SafeVMThread::getVMStackTrace(const Frame* start_frame) const {
		// Live frames sit right above the start frame, outermost first.
		std::vector<const Frame*> frames;
		for (const Frame* frame = start_frame + 1;
		     frame < runtime_data.frame_stack_end && frame->current_function != nullptr;
		     frame++)
			frames.push_back(frame);

		// A stack overflow leaves thousands of frames, so only both ends of the stack are kept.
		constexpr usize KEPT_FRAMES_PER_END = 16;

		api::StackTrace trace;
		for (usize depth = 0; depth < frames.size(); depth++) {
			if (frames.size() > 2 * KEPT_FRAMES_PER_END && depth == KEPT_FRAMES_PER_END)
				depth = frames.size() - KEPT_FRAMES_PER_END;
			trace.frames.push_back(getStackFrame(*frames[frames.size() - 1 - depth], depth));
		}
		return trace;
	}

	api::StackFrame SafeVMThread::getStackFrame(const Frame& frame, u64 depth) const {
		const auto& func = *frame.current_function;

		const auto to_location = [](const api::SourceLine& line) {
			return api::SourceLocation{ .file = line.file.str(), .line = line.line, .column = {} };
		};

		api::StackFrame result{
			.depth         = depth,
			.function_name = func.name,
			.source_name   = safe_process.getFunctionSourceName(func.name),
			.call_site     = {},
			.definition    = {},
		};
		if_opt_some(safe_process.getFunctionDefinitionLine(func.name), line) {
			result.definition = to_location(line);
		}

		// The innermost frame has no saved position.
		if (depth == 0) return result;

		// `instr` rests on the return address, one past the call.
		const auto* begin = func.bc.data();
		if (frame.instr <= begin || frame.instr > begin + func.bc.size()) return result;
		const low::LowCodePosition low_position{
			.function          = &func,
			.instruction_index = static_cast<u64>(frame.instr - begin - 1),
		};

		// The Duckling source line of the call, when the process has debug info for the function.
		if_opt_some(safe_process.mapToCodeCollectionIndex(low_position), instruction_index) {
			if_opt_some(safe_process.getInstructionSourceLine(func.name, instruction_index), line) {
				result.call_site = to_location(line);
				return result;
			}
		}

		// Else the position of the call in the bytecode file, when the code was loaded from one.
		const auto code_position = safe_process.mapToCodePosition(low_position);
		if_opt_some(code_position.source_position, position) {
			const auto [line, column] = position.getStartLineColumn();
			const auto file           = position.getSource()->getFile().getFilePath();
			result.call_site          = api::SourceLocation{
				.file   = std::string(file.strView()),
				.line   = static_cast<u64>(line),
				.column = static_cast<u64>(column),
			};
		}
		return result;
	}

	void SafeVMThread::resetFramesAbove(Frame* start_frame) {
		for (Frame* frame = start_frame + 1;
		     frame < runtime_data.frame_stack_end && frame->current_function != nullptr;
		     frame++)
			frame->resetFrameData();
	}

	void SafeVMThread::releaseSlotsAbove(Frame* start_frame, LocalSlot* first) {
		// The slot stack is contiguous, so it ends where the deepest live frame's slots do.
		LocalSlot* end = first;
		for (Frame* frame = start_frame + 1;
		     frame < runtime_data.frame_stack_end && frame->current_function != nullptr;
		     frame++)
			end = std::max(end, frame->local_slot_stack_end);
		for (LocalSlot* slot = first; slot < end; slot++) releaseLocalSlot(*slot, process_memory);
	}

	std::expected<std::vector<Box<SafeVMValue>>, ExtCError> SafeVMThread::callFromExternC(
		Frame*                      caller,
		byte*                       caller_local_stack,
		const MicroInstruction*     resume,
		base::StrID                 boundary_name,
		const low::LowFuncData&     func,
		const FunctionRunArguments& args
	) {
		if (externc_native_calls_depth >= MAX_EXTERNC_NATIVE_CALLS_DEPTH)
			return std::unexpected(
				ExtCError{ base::strConcat(
					"more than ",
					MAX_EXTERNC_NATIVE_CALLS_DEPTH,
					" nested calls from external C functions"
				) }
			);

		// The frame running the call buffer, like a start function, right above the caller.
		Frame* const boundary   = caller + 1;
		byte* const  base       = caller_local_stack + caller->current_function->local_stack_size;
		LocalSlot*   first_slot = caller->local_slot_stack_end;

		low::LowFuncData call_buffer = createStartFunctionFor(func, args);
		call_buffer.name             = boundary_name;
		const usize result_count     = func.result_types.size();

		if (boundary + 1 >= runtime_data.frame_stack_end
		    || base + call_buffer.local_stack_size >= runtime_data.local_stack_end
		    || first_slot + call_buffer.local_slot_count >= runtime_data.slot_stack_end)
			return std::unexpected(ExtCError{ "VM stack overflow" });

		// Save the caller like a call does, so stack traces and the debugger see it.
		caller->instr                    = resume;
		caller->local_stack              = caller_local_stack;
		runtime_data.frame_stack_current = caller;

		boundary->current_function      = &call_buffer;
		boundary->instr                 = nullptr;
		boundary->local_stack           = base;
		boundary->local_slot_stack_base = first_slot;
		boundary->local_slot_stack_end  = first_slot;

		const auto release_frames = [&] {
			releaseSlotsAbove(caller, first_slot);
			resetFramesAbove(caller);
		};

		externc_native_calls_depth++;
		defer(externc_native_calls_depth--);
		std::vector<Box<SafeVMValue>> results;
		const auto                    drop_results = [&] {
			for (auto& result: results) result->freeData();
			results.clear();
		};
		base::Optional<ExtCError> panic;
		try {
			Frame* frame       = boundary;
			byte*  local_stack = base;
			runInterpreter(call_buffer.bc.data(), local_stack, frame, *this);
			CORE_ASSERT(
				frame == boundary && boundary->local_slot_stack_end == first_slot + result_count,
				"A nested call ends in the boundary frame with only the results left on it"
			);
			results.reserve(result_count);
			for (usize i = 0; i < result_count; i++)
				results.push_back(safe_process.createOwnedVMValue(first_slot[i]));
		} catch (exceptions::VMRuntimeException& error) {
			try {
				drop_results();
				panic = ExtCError(
					error.what(),
					error.getVMStackTrace().has_value()
						? error.getVMStackTrace().value()
						: getVMStackTrace(runtime_data.frame_stack_base)
				);
			} catch (...) {
				release_frames();
				throw;
			}
		} catch (...) {
			release_frames();
			drop_results();
			throw;
		}
		release_frames();
		if (panic.has_value()) return std::unexpected(std::move(panic.value()));
		return results;
	}

	/**
	 * @brief Starts the execution of a function with a given name and arguments.
	 */
	void SafeVMThread::run(const std::string& func_name, const RunArguments& run_arguments) {
		for (const auto& [global, id, name]: process_program->getGlobals().allData()) {
			auto block_ref
			    = Ref(runtime_data.global_block_ref_buffer_base[global->global_block_idx]);
			if (not process_memory.isGlobalInitialized(block_ref)) {
				variant_match(global->init) {
					variant_case(low::GlobalCtorDtor, ctor_dtor) {
						if (ctor_dtor.ctor_name.has_value()) {
							const auto&      func = *process_program->getFunctions()
							                             .atMaybe(ctor_dtor.ctor_name.value())
							                             .value();
							low::LowFuncData start_function = createStartFunctionFor(func, {});
							executeFunction(start_function, func);
						}
					}
					variant_case(low::GlobalInitialValue, value_init) {
						// Copy the constant initial value bytes directly to the global's memory.
						process_memory.initializeBlockFromConstValue(block_ref, value_init.value);
					}
				}
				process_memory.setGlobalInitialized(block_ref);
			}
		}

		const auto& maybe_func
		    = process_program->getFunctions().atMaybe(base::StrID(func_name.data()));
		if (!maybe_func.has_value()) {
			throw exceptions::VMRuntimeException(
				base::strConcat("Called function '", func_name, "' does not exist.")
			);
		}
		const auto& func = *maybe_func.value();

		low::LowFuncData start_function = [&]() {
			variant_match(run_arguments) {
				variant_case(ProgramRunArguments, program_run_arguments) {
					return createProgramStartFunction(func, program_run_arguments);
				}
				variant_case(FunctionRunArguments, function_run_data) {
					return createStartFunctionFor(func, function_run_data);
				}
			}
			CORE_UNREACHABLE();
		}();

		const auto exit_value = executeFunction(start_function, func);
		applyEvent(te::Finish{ std::vector<Ref<IVMValue>>(exit_value.begin(), exit_value.end()) });
	}

	void SafeVMThread::execGlobalDestructors() {
		const auto& executing_program = process_program;
		auto        globals           = executing_program->getGlobals().allData();
		// Destructors should run in reverse order of construction so that any object depending on
		// earlier-created resources is destroyed first, preventing use-after-destruction and
		// keeping teardown safe and logically consistent.
		for (const auto& [global, id, name]: std::ranges::reverse_view(globals)) {
			auto* ctor_dtor = std::get_if<low::GlobalCtorDtor>(&global->init);
			if (!ctor_dtor || !ctor_dtor->dtor_name.has_value()) continue;

			// A global which was never constructed has nothing to destroy.
			auto block_ref
			    = Ref(runtime_data.global_block_ref_buffer_base[global->global_block_idx]);
			if (not process_memory.isGlobalInitialized(block_ref)) continue;

			const auto& func
			    = *executing_program->getFunctions()
			           .atMaybe(ctor_dtor->dtor_name.value())
			           .expect(
						   "Called function does not exist: " + ctor_dtor->dtor_name.value().str()
					   );
			low::LowFuncData start_function = createStartFunctionFor(func, {});
			executeFunction(start_function, func);
		}
	}

	std::expected<low::LowCodePosition, api::ApiError> SafeVMThread::getCurrentPosition(
		base::Optional<usize> frame_idx
	) {
		variant_match(getThreadState()) {
			variant_case_novalue(ts::Paused) {
				auto frame = runtime_data.frame_stack_current;
				// In caller frames, the instruction pointer rests on the return address (the
				// instruction after the call). We must adjust it backward by 1 to point to the
				// actual call site. One word is enough even for a call lowered to several micro
				// instructions - the adjustment only has to land inside the call's own range in
				// `instruction_mapping`.
				bool call_adjustment = false;
				if_opt_some(frame_idx, frame_index) {
					u64 frames = getNumberOfCurrentStackFrames();
					if (frame_index >= frames)
						return std::unexpected(
							api::ApiError{ api::OtherError{ "Frame index out of bounds" } }
						);

					frame = &getStackFrame(frame_index);
					if (frame_index + 1 != frames) call_adjustment = true;
				}

				auto& func = *frame->current_function;

				return low::LowCodePosition{
					.function = &func,
					.instruction_index
					= static_cast<u64>(frame->instr - func.bc.data() - (call_adjustment ? 1 : 0)),
				};
			}
			variant_default {
				return std::unexpected(
					api::ApiError{
						api::OtherError{ "wrong execution status while reading current position" } }
				);
			}
		}
		CORE_UNREACHABLE();
	}

	void SafeVMThread::stepGil() {
		if (has_gil) {
			// Check if you can hold it longer - releasing policy
			// If you can't hold it longer then
			// 1. say
			if (!safe_process.getGIL().shouldRelease()) return;
			// 2. release gil
			releaseGil();
			// 3. yield - to not reacquire instantly
			std::this_thread::yield();
		}
		// Try to acquire GIL
		acquireGil();
	}

	void SafeVMThread::releaseGilIfHeld() {
		if (has_gil) releaseGil();
	}

	void SafeVMThread::acquireGilIfNotHeld() {
		if (!has_gil) acquireGil();
	}

	void SafeVMThread::releaseGil() {
		CORE_ASSERT(has_gil, "Cannot release GIL without acquiring it first");
		has_gil = false;
		safe_process.getGIL().release();
	}

	void SafeVMThread::acquireGil() {
		CORE_ASSERT(!has_gil, "Cannot acquire GIL twice");
		safe_process.getGIL().acquire();
		has_gil = true;
	}

	void SafeVMThread::setThreadCtx(std::string str) { thread_ctx = std::move(str); }

	bool SafeVMThread::isCallableFunctionID(usize id) {
		return id != SafeVMThread::START_FUNCTION_ID;
	}

	u64 SafeVMThread::getNumberOfCurrentStackFrames() const {
		// +1 because frame_stack_current points to the current frame, not the next free slot.
		return u64(runtime_data.frame_stack_current - runtime_data.frame_stack_base) + 1;
	}

	Frame& SafeVMThread::getStackFrame(u64 frame_index) {
		return runtime_data.frame_stack_base[frame_index];
	}

	void SafeVMThread::updateGlobalDataBufferPointers(
		GlobalBufferPointersByte global_buffer_pointers
	) {
		runtime_data.global_data_buffer_base      = global_buffer_pointers.data_buffer_base;
		runtime_data.global_block_ref_buffer_base = global_buffer_pointers.blocks_buffer_base;
	}
}
