// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file extc.hpp
 * @brief External C functions: C++ functions registered in a VM process and called from bytecode
 * with `call_cfunc`.
 *
 * Each function uses one of two calling conventions (the hybrid ABI):
 *
 * - **raw** (`ExtCRawFunction`): the function reads the bytes of its arguments and writes the
 *   bytes of its results directly in the VM's variables. It is as cheap as a call can be, but each
 *   VM backend limits the VM types it allows (the safe VM: trivially copyable types, so no VM
 *   pointers and no variants), which the loader checks. A result holds the caller's current value
 *   of its variable, so the function must write every result.
 * - **value** (`ExtCValueFunction`): the function gets its arguments as VMValues (copies owned
 *   by the VM, freed after the call) and returns one VMValue per result type, in order. Any VM type
 *   is allowed.
 *
 * ```cpp
 * vm::ExtCRawReturn add(vm::ExtCContext&, const vm::ExtCRawCall& call) {
 *     vm::safeWriteBytes(call.results[0], vm::safeReadPointerBytes<i64>(call.args[0])
 *                                         + vm::safeReadPointerBytes<i64>(call.args[1]));
 *     return {};
 * }
 * ```
 *
 * Most functions are written as plain C++ functions instead, and the convention is picked for
 * them, see `extc_function.hpp`.
 *
 * Failing with an `ExtCError` (returned in the value convention, passed to `ExtCContext::fail` in
 * the raw one), or throwing any exception, makes the calling VM thread panic. Only the
 * exceptions that end the process pass through unchanged.
 *
 * A function can call VM functions with `ExtCContext::call` (or `vm::extc::call`). The call runs to
 * completion on the calling thread. A panic in it comes back as an `ExtCError`, which the function
 * can return to pass the panic on (see `EXTC_TRY`) or handle. Handling it does not roll back the VM
 * state the failed code left, e.g. a mutex it locked stays locked. While VM code called this way
 * runs, a debugger pause waits until the function returns and breakpoints in that code are ignored;
 * stopping the process still works.
 *
 * @note The interface is the same for every VM implementation, so a function must not assume a
 * concrete VMValue class.
 *
 * Guide: `vm/core/extc/readme.md`.
 */
#pragma once

#include <base/collections/optional.hpp>

#include <string_id/string_id.hpp>

#include <vm/api/data/process_info.hpp>
#include <vm/core/extc/extc_types.hpp>
#include <vm/core/vmvalue/ivmvalue.hpp>

#include <expected>

namespace vm {
	/**
	 * @brief What an external C function can do with the VM during its call.
	 * @note Only valid during the call it was passed to, on the thread of that call.
	 */
	class ExtCContext {
	public:
		ExtCContext()                              = default;
		ExtCContext(const ExtCContext&)            = delete;
		ExtCContext(ExtCContext&&)                 = delete;
		ExtCContext& operator=(const ExtCContext&) = delete;
		ExtCContext& operator=(ExtCContext&&)      = delete;
		virtual ~ExtCContext()                     = default;

		/** @brief The process the function is called in. */
		[[nodiscard]] virtual PID getPID() const = 0;

		/** @brief The name the function was registered under. */
		[[nodiscard]] virtual base::StrID functionName() const = 0;

		/** @brief The user data the function was registered with. */
		[[nodiscard]] virtual void* userData() const = 0;

		/// The user data, which must have been registered as a `T*`.
		template<class T>
		[[nodiscard]] T& userData() const {
			return *static_cast<T*>(userData());
		}

		/**
		 * @brief Creates a zeroed value for the `index`-th result of the called function. Fails in
		 * the raw convention and for an `index` past the last result.
		 * @note The value belongs to the function until it is returned or freed with `freeVMValue`.
		 */
		[[nodiscard]] virtual std::expected<Box<IVMValue>, ExtCError> createResultVMValue(usize index)
		    = 0;

		/**
		 * @brief Ends a raw-convention call with `error`: `return ctx.fail(error);`.
		 * @note A value-convention function returns its error instead; calling `fail` there fails
		 * the call too.
		 */
		virtual ExtCRawReturn fail(ExtCError error) = 0;

		/**
		 * @brief Creates a zeroed value of the VM type named `vm_type`. Fails for an unknown type.
		 * @note The value belongs to the function until it is returned or freed with `freeVMValue`.
		 */
		[[nodiscard]] virtual std::expected<Box<IVMValue>, ExtCError> createVMValue(
			base::StrID vm_type
		) = 0;

		/**
		 * @brief Frees a value created with `createResultVMValue`, `createVMValue` or returned by
		 * `call`.
		 * @note A created value that is neither returned nor freed leaks, also when the function
		 * throws. Throws for a value of another process or one already freed.
		 */
		virtual void freeVMValue(Box<IVMValue>&& value) = 0;

		/** @brief The VM function named `name`, if there is one. */
		[[nodiscard]] virtual base::Optional<ExtCFunctionHandle> findFunction(base::StrID name) = 0;

		/** @brief The VM function a function value refers to. Fails for a null function value. */
		[[nodiscard]] virtual std::expected<ExtCFunctionHandle, ExtCError> functionFromValue(
			const IVMValue& value
		) = 0;

		/** @brief Like `functionFromValue`, for the bytes of a function value (raw convention). */
		[[nodiscard]] virtual std::expected<ExtCFunctionHandle, ExtCError> functionFromBytes(
			const byte* value
		) = 0;

		/**
		 * @brief Calls the VM function `function` with `args`, which must have its parameter types.
		 * @return Its results, which belong to the caller (free them with `freeVMValue`), or why
		 * the call failed: the panic it ended with, or an invalid handle or argument, too deeply
		 * nested calls or a VM stack overflow, in which case it did not run.
		 * @note The VM code it runs can let other VM threads of the process run before it returns.
		 */
		[[nodiscard]] virtual std::expected<ExtCValueResults, ExtCError> call(
			ExtCFunctionHandle function, ExtCValueArgs args
		) = 0;
	};
}
