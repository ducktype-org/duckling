// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "safe_extc_context.hpp"

#include <base/extend_cpp/defer.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <vm/core/extc/extc_invoke.hpp>
#include <vm/core/safe/exceptions.hpp>
#include <vm/core/safe/safe_vmprocess.hpp>
#include <vm/core/safe/vmvalue/safe_vmvalue.hpp>

namespace {
	[[noreturn]] void panic(const vm::low::LowExternCFunction& function, std::string_view reason) {
		throw vm::exceptions::VMExtCFunctionPanic(
			base::strConcat("'", function.name, "': ", reason)
		);
	}
}

void vm::SafeExtCContext::callRaw(
	SafeVMProcess& process, Frame* frame, const low::LowExternCFunction& function
) {
	const usize arg_count    = function.parameters.size();
	const usize result_count = function.result_types.size();
	LocalSlot*  first_arg    = frame->local_slot_stack_end - arg_count;
	LocalSlot*  first_result = first_arg - result_count;

	const ExtCRawCall call{
		.args    = ExtCRawArgs(&first_arg->data, sizeof(LocalSlot), arg_count),
		.results = ExtCRawResults(&first_result->data, sizeof(LocalSlot), result_count),
	};

	CORE_ASSERT(
		base::holds<Ref<ExtCRawFunction>>(function.function),
		"the lowering picked the raw convention"
	);
	const auto      raw_function = std::get<Ref<ExtCRawFunction>>(function.function);
	SafeExtCContext ctx(process, function, true);
	const auto      returned = invokeExtCFunction(
		[&] { return (*raw_function)(ctx, call); },
		[&](ExtCError error) { return ctx.fail(std::move(error)); }
	);
	if (returned != ExtCRawReturn::Ok || ctx.raw_error.has_value()) [[unlikely]] {
		if (!ctx.raw_error.has_value()) panic(function, "failed without an error");
		panic(function, std::string_view(ctx.raw_error.value().message));
	}
}

void vm::SafeExtCContext::callValue(
	SafeVMProcess& process, Frame* frame, const low::LowExternCFunction& function
) {
	const usize arg_count    = function.parameters.size();
	const usize result_count = function.result_types.size();
	LocalSlot*  first_arg    = frame->local_slot_stack_end - arg_count;
	LocalSlot*  first_result = first_arg - result_count;

	CORE_ASSERT(
		base::holds<Ref<ExtCValueFunction>>(function.function),
		"the lowering picked the value convention"
	);
	SafeExtCContext ctx(process, function, false);

	std::vector<Box<SafeVMValue>> args;
	std::vector<CRef<IVMValue>>   arg_refs;
	args.reserve(arg_count);
	arg_refs.reserve(arg_count);
	defer(for (auto& arg : args) arg->freeData());
	for (usize i = 0; i < arg_count; i++) {
		args.push_back(process.createOwnedVMValue(first_arg[i]));
		arg_refs.emplace_back(args.back().get());
	}

	const auto value_function = std::get<Ref<ExtCValueFunction>>(function.function);
	auto       returned       = invokeExtCFunction(
		[&] { return (*value_function)(ctx, arg_refs); },
		[](ExtCError error) -> ExtCValueReturn { return std::unexpected(std::move(error)); }
	);
	if (!returned.has_value()) panic(function, returned.error().message);

	auto& results = returned.value();
	// Runs while a panic unwinds too, so it must not throw: values that are not ours to free are
	// only dropped.
	defer(for (auto& result : results) {
		auto* safe = dynamic_cast<SafeVMValue*>(result.get());
		if (safe != nullptr && safe->getPID() == process.getPID() && !safe->pointer.isNull())
			safe->freeData();
	});
	if (ctx.raw_error.has_value()) panic(function, std::string_view(ctx.raw_error.value().message));
	if (results.size() != result_count)
		panic(
			function,
			base::strConcat("returned ", results.size(), " results, expected ", result_count)
		);

	for (usize i = 0; i < result_count; i++) {
		// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
		const auto* result = dynamic_cast<const SafeVMValue*>(results[i].get());
		if (result == nullptr || result->getPID() != process.getPID())
			panic(function, base::strConcat("result ", i, " does not belong to this process"));
		// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
		const TypeCRef& expected = function.result_types[i];
		if (result->type.get() != expected.get())
			panic(
				function,
				base::strConcat(
					"result ",
					i,
					" has type '",
					result->type->getName(),
					"', expected '",
					expected->getName(),
					"'"
				)
			);
		if (result->pointer.isNull()) panic(function, base::strConcat("result ", i, " was freed"));
		result->exportToSlot(first_result[i]);
	}
}

vm::PID vm::SafeExtCContext::getPID() const { return process.getPID(); }

vm::ExtCRawReturn vm::SafeExtCContext::fail(ExtCError error) {
	raw_error = std::move(error);
	return ExtCRawReturn::Failed;
}

base::StrID vm::SafeExtCContext::functionName() const { return function.name; }

void* vm::SafeExtCContext::userData() const { return function.user_data; }

std::expected<Box<vm::IVMValue>, vm::ExtCError> vm::SafeExtCContext::createResultVMValue(
	usize index
) {
	if (raw)
		return std::unexpected(
			ExtCError{ "a raw-convention function writes its results instead of creating them" }
		);
	if (index >= function.result_types.size())
		return std::unexpected(
			ExtCError{ base::strConcat(
				"result ",
				index,
				" requested from a function with ",
				function.result_types.size(),
				" results"
			) }
		);
	// NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-avoid-unchecked-container-access)
	return Box<IVMValue>(process.createOwnedVMValue(function.result_types[index]));
}

std::expected<Box<vm::IVMValue>, vm::ExtCError> vm::SafeExtCContext::createVMValue(
	base::StrID vm_type
) {
	auto type = process.getLoadedProgram()->getTypes().atMaybe(vm_type);
	if (!type.has_value())
		return std::unexpected(ExtCError{ base::strConcat("unknown VM type '", vm_type, "'") });
	return Box<IVMValue>(process.createOwnedVMValue(type.value()));
}

void vm::SafeExtCContext::freeVMValue(Box<IVMValue>&& value) {
	Box<IVMValue> owned = std::move(value);
	auto*         safe  = dynamic_cast<SafeVMValue*>(owned.get());
	if (safe == nullptr || safe->getPID() != process.getPID())
		throw exceptions::VMValueMismatchException("the value belongs to another process");
	if (safe->pointer.isNull()) throw exceptions::VMDoubleFreeException();
	safe->freeData();
}
