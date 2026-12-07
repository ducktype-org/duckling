// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/collections/optional.hpp>
#include <base/types/ints.hpp>

#include <vm/api/data/api_error.hpp>
#include <vm/api/data/response.hpp>
#include <vm/api/data/status.hpp>
#include <vm/core/extc/extc_types.hpp>
#include <vm/core/process/interface_types.hpp>
#include <vm/core/safe/low_program/low_program.hpp>
#include <vm/core/safe/memory/memory.hpp>
#include <vm/core/safe/memory/thread_stack.hpp>
#include <vm/core/thread/ivmthread.hpp>
#include <vm/core/thread/kill_process_exception.hpp>
#include <vm/core/vmvalue/ivmvalue.hpp>

#include <limits>

#ifdef ENABLE_JIT
	#include <vm/core/jit/jit_compiler.hpp>
#endif


#include <expected>

namespace vm {
	// Forward declarations
	namespace builtins {
		class FunctionHandlers;
	}

	class SafeVMProcess;
	class SafeVMValue;

	/**
	 * @brief Frames are on stack, this is the maximum number of frame pointers available.
	 */
	constexpr u64 FRAME_COUNT = ThreadStack::FRAMES_LENGTH;

	/**
	 * @brief Number of fixed and preallocated stack bytes.
	 */
	constexpr u64 STACK_LENGTH = ThreadStack::STACK_LENGTH;

	/**
	 * @brief This structure holds pointers to `frame_stack`, `local_stack`, `slot_stack`
	 * and global buffer vectors for fast access during runtime.
	 *
	 * Note that these pointers are non-owning and just for easier access (less dereferencing)
	 * from the opcode functions.
	 *
	 * `frame_stack` is a vector of frames, that we use like a stack. Top of the stack is saved in
	 * the `frame` argument passed inside opcode functions, which is also the current frame.
	 * `local_stack_reserved` is one continuous block of memory, from which every function gets it's
	 * own chunk. It also behaves like a stack, but can be moved forward by many bytes, so
	 * `local_stack_top` is kept to remember where the top of the stack currently is.
	 */
	struct RuntimeData final {
		Frame* frame_stack_base;     /// Pointer to the first frame from `frame_stack` vector.
		Frame* frame_stack_end;      /// Pointer to the first value not allocated.
		Frame* frame_stack_current;  /// Pointer to the current frame - used only when debugging.

		byte* local_stack_base;      /// Pointer to the start of `local_stack_reserved`.
		byte* local_stack_end;       /// Pointer to the first value not allocated.

		LocalSlot* slot_stack_base;  /// Pointer to the start of the local variable slot stack.
		LocalSlot* slot_stack_end;   /// Pointer to the first value not allocated.

		byte*   global_data_buffer_base;       /// Pointer to the start of global data buffer.
		Block** global_block_ref_buffer_base;  /// Pointer to the start of global block ref buffer.

		RuntimeData(Ref<ThreadStack> stack, GlobalBufferPointersByte global_buffer_pointers):
			  frame_stack_base(stack->getFrameStack()->data()),
			  frame_stack_end(stack->getFrameStack()->data() + stack->getFrameStack()->size()),
			  frame_stack_current(stack->getFrameStack()->data()),
			  local_stack_base(stack->getLocalStack()->data()),
			  local_stack_end(stack->getLocalStack()->data() + stack->getLocalStack()->size()),
			  slot_stack_base(stack->getSlotStack()->data()),
			  slot_stack_end(stack->getSlotStack()->data() + stack->getSlotStack()->size()),
			  global_data_buffer_base(global_buffer_pointers.data_buffer_base),
			  global_block_ref_buffer_base(global_buffer_pointers.blocks_buffer_base) {}
	};

	/**
	 * @brief Safe implementation of the IVMThread interface.
	 */
	class SafeVMThread final: public IVMThread {
	private:
		RuntimeData runtime_data;

		/**
		 * @brief Link to parent process.
		 */
		SafeVMProcess& safe_process;

		/**
		 * @brief Parent process'es memory.
		 */
		Memory& process_memory;
		/**
		 * @brief Parent process'es program.
		 */
		CRef<vm::low::ILowVMProgram> process_program;

		/**
		 * @brief True if a thread currently occupies GIL.
		 */
		bool has_gil = false;

		/**
		 * @brief Mock ID of the VM program start function.
		 * This has to be declared explicitly because the start function object is never
		 * inserted into the `functions` collection, so it doesn't have a real ID; this ID should
		 * never be assigned to a real function.
		 */
		static constexpr usize START_FUNCTION_ID = std::numeric_limits<usize>::max();

		/**
		 * @brief Stores exit value of the last ran function. ExecutionCompleted exec status can
		 * store a reference to this object.
		 */
		base::Optional<std::vector<Ref<SafeVMValue>>> exit_value_storage{};

		/// How many VM function calls made by external C functions are running on this thread.
		u32 native_depth = 0;

		/// Limit of `native_depth`; each level also uses the C++ stack.
		static constexpr u32 MAX_NATIVE_DEPTH = 256;

		/**
		 * @brief Thread context - currently just the name of the function that will be used in
		 * builtin spawn thread.
		 */
		std::string thread_ctx;

		/**
		 * @brief RAII object guaranteeing the release of the GIL lock.
		 */
		struct ScopedGilGuard final {
			SafeVMThread& thread;
			explicit ScopedGilGuard(SafeVMThread& t);
			ScopedGilGuard(const ScopedGilGuard&)            = delete;
			ScopedGilGuard& operator=(const ScopedGilGuard&) = delete;
			~ScopedGilGuard();
		};

		/**
		 * @brief RAII guard for a blocking wait (IO, mutex, a condition variable):
		 * reports the thread as sleeping and releases the GIL on construction, then reacquires the
		 * GIL and reports the thread as running again when the scope ends.
		 *
		 * @note The thread must be `Running` when the guard is created.
		 */
		struct ScopedBlockingWait final {
			SafeVMThread& thread;
			explicit ScopedBlockingWait(SafeVMThread& t);
			ScopedBlockingWait(const ScopedBlockingWait&)            = delete;
			ScopedBlockingWait& operator=(const ScopedBlockingWait&) = delete;
			~ScopedBlockingWait();
		};

		/**
		 * @brief Creates a list of instructions, which initialize the argv table and populate it
		 * with given command line `args`, push the argc and *argv blocks onto mains local stack,
		 * perform the call and deinitialize the argv table when main returns.
		 */
		[[nodiscard]] low::LowFuncData createProgramStartFunction(
			const low::LowFuncData& func, const ProgramRunArguments& args
		) const;

		/**
		 * @brief Creates a list of instructions, which push the passed `func_args` onto the local
		 * stack and perform a call to `func`.
		 */
		[[nodiscard]] low::LowFuncData createStartFunctionFor(
			const low::LowFuncData& func, const FunctionRunArguments& func_args
		) const;

		/**
		 * @brief This is the primary function to call to start execution on the VM.
		 * It calls both the main function when running the program and single functions called by
		 * the `runFunction` endpoint. It starts the execution beginning with the first instruction
		 * in the start_function bytecode vector.
		 * @param start_function - the code of the start function.
		 * @param func - the function to execute.
		 * @return Mutable references to the SafeVMValues returned by the program
		 */
		std::vector<Ref<SafeVMValue>> executeFunction(
			const low::LowFuncData& start_function, const low::LowFuncData& func
		);

		/**
		 * @brief The DVM call stack above `start_frame`, most recent call first. Used when a
		 * runtime error escapes the interpreter.
		 * @details In tail-call mode the current frame lives only in registers, so the stack is
		 * read from the frames themselves: `ret` resets every frame it pops, which makes the live
		 * frames exactly those with a function set. A very deep stack (a stack overflow) keeps
		 * only its two ends. Each frame is filled in by `getStackFrame`.
		 */
		[[nodiscard]] api::StackTrace getVMStackTrace(const Frame* start_frame) const;

		/**
		 * @brief What the process knows about `frame`, which is `depth` calls away from the most
		 * recent one: its function's mangled and Duckling names, where the function is defined,
		 * and its call site. A caller frame resumes after its call, so its call site is the
		 * instruction before its saved position: its Duckling file and line when the process has
		 * debug info for it, else its position in the bytecode file. The innermost frame
		 * (`depth == 0`) has no saved position, so it has no call site.
		 */
		[[nodiscard]] api::StackFrame getStackFrame(const Frame& frame, u64 depth) const;

		/**
		 * @brief Clears the frames which a runtime error left above `start_frame`.
		 * @details A normal return (`ret`) clears each frame it leaves, but an exception skips
		 * it, so these frames keep their function. `getVMStackTrace` takes every frame with a
		 * function as live. Without this, the next error on this thread would also list the
		 * frames of the old one. This happens e.g. when the main thread panicked: the global
		 * destructors then run on the same thread, and one of them can panic too.
		 */
		void resetFramesAbove(Frame* start_frame);

		/// Releases the local variables on the slot stack from `first` up to the deepest frame
		/// above `start_frame` that a runtime error left.
		void releaseSlotsAbove(Frame* start_frame, LocalSlot* first);

		void execGlobalDestructors() override;

		/**
		 * @brief Opcode of the instruction the thread would execute next. `breakpoint`
		 * gets resolved to the instruction it replaced.
		 */
		[[nodiscard]] low::MicroOpcode getCurrentOpcode() const;

	protected:
		void executeOneStep() override;

		[[nodiscard]] bool isAtExecutionEnd() const override;

	public:
		SafeVMThread(api::ThreadID thread_id, SafeVMProcess& process);

		/**
		 * @brief Calls `func` with `args` for an external C function running in the frame
		 * `caller`, from a frame named `boundary_name` right above it.
		 * @param resume Where `caller` continues afterwards, shown in stack traces.
		 * @return The results, which belong to the external C function, or the panic `func`
		 * ended with, or why it could not start (too deeply nested calls, a VM stack overflow).
		 * Its frames and local variables are released either way.
		 */
		std::expected<std::vector<Box<SafeVMValue>>, ExtCError> callFromNative(
			Frame*                      caller,
			byte*                       caller_local_stack,
			const MicroInstruction*     resume,
			base::StrID                 boundary_name,
			const low::LowFuncData&     func,
			const FunctionRunArguments& args
		);

		/**
		 * @brief Run a single function with given parameters.
		 */
		void run(const std::string& func_name, const RunArguments& run_arguments) override;

		std::expected<low::LowCodePosition, api::ApiError> getCurrentPosition(
			base::Optional<usize> frame_idx = std::nullopt
		);

		friend class SafeVMProcess;
		friend class OpFuns;
		friend class SafeExtCContext;
		friend class builtins::FunctionHandlers;

		/**
		 * @brief Runs GIL logic. Should be called periodically to allow GIL release.
		 *
		 * If thread does not have GIL then acquires it.
		 * If thread already has GIL:
		 *   -> if the GIL should be released, releases it
		 *   -> otherwise does nothing.
		 */
		void stepGil();

		/**
		 * @brief Releases the GIL if it's taken.
		 */
		void releaseGilIfHeld() override;

		/**
		 * @brief Reacquires the GIL if it's not taken already.
		 */
		void acquireGilIfNotHeld() override;

		/**
		 * @brief Releases GIL.
		 */
		void releaseGil();

		/**
		 * @brief Acquires GIL.
		 */
		void acquireGil();

		/**
		 * @brief Sets name of the function that will be used in builtin spawn thread.
		 */
		void setThreadCtx(std::string);

		/**
		 * @brief Gets name of the function that will be used in builtin spawn thread.
		 */
		[[nodiscard]] const std::string& getThreadCtx() const { return thread_ctx; }

		/**
		 * @brief Checks if the function with the specified ID can be called from the runtime.
		 * @note By correctness of the compiler, this only checks if the function is not the start
		 * function.
		 */
		static bool isCallableFunctionID(usize id);

		[[nodiscard]] u64 getNumberOfCurrentStackFrames() const override;

		Frame& getStackFrame(u64 frame_index);

		/**
		 * @brief Update the pointers to the global data buffer and global blocks buffer.
		 * For now only the VMProcess calls this function after the global data memory is
		 * reallocated and the pointers change.
		 */
		void updateGlobalDataBufferPointers(GlobalBufferPointersByte global_buffer_pointers);
	};

	/**
	 * @brief This is a low level function to run the interpreter, until the `exit` instruction
	 * appears. Probably shouldn't be called directly, look into `executeFunction` first.
	 *
	 * @param instr - the first instruction that to be executed
	 */
	void runInterpreter(
		const MicroInstruction* instr, byte*& local_stack, Frame*& frame, SafeVMThread& thread
	);
}
