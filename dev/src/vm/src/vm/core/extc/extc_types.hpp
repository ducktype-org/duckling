// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/pointers/box.hpp>
#include <base/pointers/ref.hpp>
#include <base/types/ints.hpp>

#include <vm/api/data/process_info.hpp>
#include <vm/api/data/stack_trace.hpp>

#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace vm {
	class IVMValue;
	class ExtCContext;

	/** @brief Why an external C function failed. The VM turns it into a panic. */
	struct ExtCError final {
		ExtCError() = default;

		explicit ExtCError(std::string message, base::Optional<api::StackTrace> vm_stack_trace = {}):
			  message(std::move(message)),
			  vm_stack_trace(std::move(vm_stack_trace)) {}

		/// Shown in the panic.
		std::string message;
		/// The VM call stack of a panic in VM code the function called, if that is the cause.
		base::Optional<api::StackTrace> vm_stack_trace;
	};

	/// A VM function an external C function can call, see `ExtCContext::call`.
	struct ExtCFunctionHandle final {
		/// What it means depends on the VM implementation.
		u64 raw = 0;
		/// Only this process can call it.
		PID process;
	};

	/// Value convention: arguments, copies owned by the VM for the call's duration.
	using ExtCValueArgs = std::span<const CRef<IVMValue>>;

	/// Value convention: results, in the order of the function's result types.
	using ExtCValueResults = std::vector<Box<IVMValue>>;

	/// Value convention: the results, or why the function failed.
	using ExtCValueReturn = std::expected<ExtCValueResults, ExtCError>;

	/// An external C function using the value convention, see `vm/core/extc/extc.hpp`.
	using ExtCValueFunction = ExtCValueReturn(ExtCContext& ctx, ExtCValueArgs args);

	/**
	 * @brief Read-only list of `count` pointers that are `stride` bytes apart, which lets the VM
	 * pass pointers stored inside its own structures without copying them out.
	 */
	template<class POINTER>
	class ExtCPointerList final {
	private:
		const byte* first  = nullptr;
		usize       stride = 0;
		usize       count  = 0;

	public:
		constexpr ExtCPointerList() = default;

		ExtCPointerList(const POINTER* first, usize stride, usize count):
			  first(reinterpret_cast<const byte*>(first)),
			  stride(stride),
			  count(count) {}

		explicit ExtCPointerList(std::span<const POINTER> pointers):
			  ExtCPointerList(pointers.data(), sizeof(POINTER), pointers.size()) {}

		[[nodiscard]] POINTER operator[](usize index) const {
			CORE_ASSERT(index < count, "ExtC pointer list index out of range");
			POINTER pointer;
			std::memcpy(&pointer, first + (index * stride), sizeof(POINTER));
			return pointer;
		}

		[[nodiscard]] usize size() const { return count; }

		[[nodiscard]] bool empty() const { return count == 0; }
	};

	/// Raw convention: the bytes of each argument.
	using ExtCRawArgs = ExtCPointerList<const byte*>;

	/// Raw convention: where to write the bytes of each result.
	using ExtCRawResults = ExtCPointerList<byte*>;

	/// Raw convention: the arguments and results of one call.
	struct ExtCRawCall final {
		ExtCRawArgs    args;
		ExtCRawResults results;
	};

	/**
	 * @brief Raw convention: how the call ended. `{}` is success; a failure is returned with
	 * `ExtCContext::fail`, which keeps its error.
	 */
	enum class [[nodiscard]] ExtCRawReturn : uint8_t {
		Ok,
		Failed,
	};

	/// An external C function using the raw convention, see `vm/core/extc/extc.hpp`.
	using ExtCRawFunction = ExtCRawReturn(ExtCContext& ctx, const ExtCRawCall& call);

	/// An external C function in either convention.
	using ExtCFunction = std::variant<Ref<ExtCRawFunction>, Ref<ExtCValueFunction>>;
}
