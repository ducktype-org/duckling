// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <vm_tester_utils.hpp>

#include <vm/api/vm.hpp>
#include <vm/core/extc/extc_function.hpp>
#include <vm/core/safe/exceptions.hpp>

#include <array>
#include <expected>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>

namespace simple {
	i64 add(i64 a, i64 b) { return a + b; }
}

namespace void_func {
	i64 global_value = 0;

	void voidTester(i64 a) {
		std::cerr << "called void_tester with a = " << a << "\n";
		global_value = a;
	}

	i64 counter = 0;

	void voidNoArgs() {
		std::cerr << "called void_no_args\n";
		counter++;
	}
}

namespace cpp_vector {
	std::vector<i64> vec;

	std::vector<i64>* vecSpawn() { return &vec; }

	std::vector<i64>* vecPushBack(std::vector<i64>* vec, i64 value) {
		vec->push_back(value);
		return vec;
	}

	u64 vecSize(std::vector<i64>* vec) { return vec->size(); }
}

namespace global_opaque {
	std::vector<i64> vec;

	void vecPushBack(std::vector<i64>* vec, i64 value) { vec->push_back(value); }

	u64 vecSize(std::vector<i64>* vec) { return vec->size(); }
}

namespace hybrid {
	i64 sumFloats(double a, float b) { return static_cast<i64>((a + b) * 10); }

	i64 addValue(vm::extc::Value<"i64"> a, i64 b) { return a.value.readBytes<i64>() + b; }

	std::tuple<i64, i64> divMod(i64 a, i64 b) { return { a / b, a % b }; }

	std::tuple<i64, i64> divModValue(vm::extc::Value<"i64"> a, i64 b) {
		return divMod(a.value.readBytes<i64>(), b);
	}

	std::expected<i64, vm::ExtCError> failRaw(i64 /*unused*/) {
		return std::unexpected(vm::ExtCError{ "boom raw" });
	}

	std::expected<i64, vm::ExtCError> failValue(vm::extc::Value<"i64"> /*unused*/) {
		return std::unexpected(vm::ExtCError{ "boom value" });
	}

	i64 throwing(i64 /*unused*/) { throw std::runtime_error("oops"); }

	i64 readUserData(vm::ExtCContext& ctx) { return ctx.userData<i64>(); }

	/// Returns an `i32` value for its `i64` result.
	vm::ExtCValueReturn wrongResultType(vm::ExtCContext& ctx, vm::ExtCValueArgs /*args*/) {
		auto value = ctx.createValue(base::StrID("i32"));
		if (!value.has_value()) return std::unexpected(value.error());
		vm::ExtCValueResults results;
		results.push_back(std::move(*value));
		return results;
	}

	/// A value no VM created.
	class ForeignValue final: public vm::IVMValue {
	public:
		[[nodiscard]] base::CRef<vm::code::valid_type::ValidType> getType() const override {
			throw std::logic_error("unused");
		}

		[[nodiscard]] vm::code::valid_type::ValidTypeID getTypeID() const override {
			throw std::logic_error("unused");
		}

		[[nodiscard]] Bytes getDataSize() const override { return Bytes(sizeof(bytes)); }

		[[nodiscard]] base::Optional<vm::InterpretedDataVariant> readData() const override {
			return {};
		}

		void importDataFrom(const vm::IVMValue& /*source*/) override {}

		[[nodiscard]] vm::PID getPID() const override { return vm::PID::fromU64(0); }

		[[nodiscard]] byte* getBytes() override { return bytes.data(); }

		[[nodiscard]] const byte* getBytes() const override { return bytes.data(); }

		void dprint(std::ostream& /*out*/, const std::string& /*indent*/) const override {}

	private:
		std::array<byte, 8> bytes{};
	};

	vm::ExtCValueReturn foreignResult(vm::ExtCContext& /*ctx*/, vm::ExtCValueArgs /*args*/) {
		vm::ExtCValueResults results;
		results.emplace_back(makeBox<ForeignValue>());
		return results;
	}

	vm::ExtCRawReturn takesPointer(vm::ExtCContext& /*ctx*/, const vm::ExtCRawCall& /*call*/) {
		return {};
	}

	vm::ExtCRawReturn failsWithoutError(vm::ExtCContext& /*ctx*/, const vm::ExtCRawCall& /*call*/) {
		return vm::ExtCRawReturn::Failed;
	}

	vm::ExtCValueReturn failsThenReturns(vm::ExtCContext& ctx, vm::ExtCValueArgs /*args*/) {
		[[maybe_unused]] auto ignored = ctx.fail(vm::ExtCError{ "not lost either" });
		auto                  result  = ctx.createResult(0);
		if (!result.has_value()) return std::unexpected(std::move(result.error()));
		vm::ExtCValueResults results;
		results.push_back(std::move(*result));
		return results;
	}

	vm::ExtCRawReturn failsThenOk(vm::ExtCContext& ctx, const vm::ExtCRawCall& /*call*/) {
		[[maybe_unused]] auto ignored = ctx.fail(vm::ExtCError{ "not lost" });
		return vm::ExtCRawReturn::Ok;
	}

	/// Returns a copy of its only argument.
	vm::ExtCValueReturn copyArg(vm::ExtCContext& ctx, vm::ExtCValueArgs args) {
		auto result = ctx.createResult(0);
		if (!result.has_value()) return std::unexpected(result.error());
		(*result)->importDataFrom(*args[0]);
		vm::ExtCValueResults results;
		results.push_back(std::move(*result));
		return results;
	}

	vm::ExtCValueReturn noResults(vm::ExtCContext& /*ctx*/, vm::ExtCValueArgs /*args*/) {
		return vm::ExtCValueResults{};
	}

	i64 readThrough(vm::extc::Value<"ptr_i64"> pointer) {
		const auto pointed
			= pointer.value.readData<vm::interpreted_data_variant::Pointer>().value();
		return static_cast<i64>(pointed.referenced.value()
		                            ->readData<vm::interpreted_data_variant::Primitive>()
		                            .value()
		                            .value);
	}

	/// Passes a pointer to a local holding 42 to `native` and prints its result, or what the
	/// result points to.
	std::string pointerProgram(std::string_view native, std::string_view result_type) {
		const bool returns_pointer = result_type == "ptr_i64";
		return base::strConcat(
			"function main { i64, ptr_argv } -> { i64 } {\n"
			"    init_pany_type x, i64;\n"
			"    mov_p64_imm x, 42;\n"
			"    init_pany_type res, ",
			result_type,
			";\n"
			"    init_pany_type arg, ptr_i64;\n"
			"    ref_pptr_pany arg, x;\n"
			"    call_cfunc ",
			native,
			";\n",
			returns_pointer ? "    init_pany_type out, i64;\n"
							  "    load_pany_pptr out, res;\n"
							  "    output_p64 out;\n"
							  "    deinit;\n"
							: "    output_p64 res;\n",
			"    deinit;\n"
			"    deinit;\n"
			"    mov_p64_imm ret0, 0;\n"
			"    deinit;\n"
			"    deinit;\n"
			"    ret;\n"
			"}\n"
		);
	}

	constexpr std::string_view VARIANT_TYPES
		= "type primitive: i8 1\n"
		  "type variant: num_or_flag { i64, i8 }\n";

	/// Passes a variant holding 42 to `copy_variant` and prints the `i64` of its result.
	constexpr std::string_view VARIANT_PROGRAM = R"(
function main { i64, ptr_argv } -> { i64 } {
    init_pany_type res, num_or_flag;
    init_pany_type arg, num_or_flag;
    variantSetInner_pvnt_type arg, i64;
    init_pany_type ptr, ptr_i64;
    variantGetInner_pptr_pvnt_type ptr, arg, i64;
    init_pany_type x, i64;
    mov_p64_imm x, 42;
    store_pptr_pany ptr, x;
    deinit;
    deinit;
    call_cfunc copy_variant;
    init_pany_type out_ptr, ptr_i64;
    variantGetInner_pptr_pvnt_type out_ptr, res, i64;
    init_pany_type out, i64;
    load_pany_pptr out, out_ptr;
    output_p64 out;
    deinit;
    deinit;
    deinit;
    mov_p64_imm ret0, 0;
    deinit;
    deinit;
    ret;
}
)";
}

namespace reentrant {
	/// A function value of the VM type `fn_i64`.
	struct FnI64 {
		u64 id;
	};
}

template<>
struct vm::extc::VmType<reentrant::FnI64> final {
	static constexpr const char* NAME = "fn_i64";
	static constexpr usize       SIZE = sizeof(reentrant::FnI64);
};

namespace reentrant {
	using Result = std::expected<i64, vm::ExtCError>;

	Result callDouble(vm::ExtCContext& ctx, i64 x) { return vm::extc::call<i64>(ctx, "double", x); }

	Result sumDoubles(vm::ExtCContext& ctx, i64 n) {
		auto handle = ctx.findFunction(base::StrID("double"));
		if (!handle.has_value()) return std::unexpected(vm::ExtCError{ "no `double`" });
		i64 sum = 0;
		for (i64 i = 1; i <= n; i++) {
			EXTC_TRY(doubled, vm::extc::call<i64>(ctx, handle.value(), i));
			sum += doubled;
		}
		return sum;
	}

	Result applyFn(vm::ExtCContext& ctx, FnI64 function, i64 x) {
		EXTC_TRY(handle, ctx.functionFromBytes(reinterpret_cast<const byte*>(&function.id)));
		return vm::extc::call<i64>(ctx, handle, x);
	}

	Result applyFnValue(vm::ExtCContext& ctx, vm::extc::Value<"fn_i64"> function, i64 x) {
		EXTC_TRY(handle, ctx.functionFromValue(function.value));
		return vm::extc::call<i64>(ctx, handle, x);
	}

	/// Fibonacci, recursing through the VM function `fib_vm`, which calls this one back.
	Result fibNative(vm::ExtCContext& ctx, i64 n) {
		if (n < 2) return n;
		EXTC_TRY(a, vm::extc::call<i64>(ctx, "fib_vm", n - 1));
		EXTC_TRY(b, vm::extc::call<i64>(ctx, "fib_vm", n - 2));
		return a + b;
	}

	Result callExplode(vm::ExtCContext& ctx, i64 x) {
		return vm::extc::call<i64>(ctx, "explode", x);
	}

	/// Value convention: passes a nested panic to `fail` and still returns a result.
	i64 failWithNestedPanic(vm::ExtCContext& ctx, vm::extc::Value<"i64"> x) {
		auto exploded = vm::extc::call<i64>(ctx, "explode", x);
		if (!exploded.has_value()) std::ignore = ctx.fail(std::move(exploded.error()));
		return 0;
	}

	i64 handleExplode(vm::ExtCContext& ctx, i64 x) {
		auto result = vm::extc::call<i64>(ctx, "explode", x);
		return result.has_value() ? result.value() : 7;
	}

	/// Recurses through the VM function `deep_vm` without an end.
	Result deep(vm::ExtCContext& ctx, i64 n) { return vm::extc::call<i64>(ctx, "deep_vm", n + 1); }

	Result wrongArgType(vm::ExtCContext& ctx, i64 x) {
		return vm::extc::call<i64>(ctx, "double", static_cast<i32>(x));
	}

	Result unknownName(vm::ExtCContext& ctx, i64 x) {
		return vm::extc::call<i64>(ctx, "no_such_function", x);
	}

	Result wrongResultCount(vm::ExtCContext& ctx, i64 x) {
		EXTC_TRY(results, (vm::extc::call<i64, i64>(ctx, "double", x)));
		return std::get<0>(results);
	}

	Result wrongResultType(vm::ExtCContext& ctx, i64 x) {
		EXTC_TRY(result, vm::extc::call<i32>(ctx, "double", x));
		return i64{ result };
	}

	Result invalidFunctionValue(vm::ExtCContext& ctx, i64 x) {
		const u64 id = 1'000'000;
		EXTC_TRY(handle, ctx.functionFromBytes(reinterpret_cast<const byte*>(&id)));
		return vm::extc::call<i64>(ctx, handle, x);
	}

	/// Calls `double` through a handle of `double` changed by `change`.
	template<class CHANGE>
	Result callChangedHandle(vm::ExtCContext& ctx, i64 x, CHANGE change) {
		auto found = ctx.findFunction(base::StrID("double"));
		if (!found.has_value()) return std::unexpected(vm::ExtCError("no VM function 'double'"));
		vm::ExtCFunctionHandle handle = found.value();
		change(handle);
		return vm::extc::call<i64>(ctx, handle, x);
	}

	Result foreignHandle(vm::ExtCContext& ctx, i64 x) {
		return callChangedHandle(ctx, x, [](vm::ExtCFunctionHandle& handle) {
			handle.process = vm::PID::bad();
		});
	}

	Result invalidHandle(vm::ExtCContext& ctx, i64 x) {
		return callChangedHandle(ctx, x, [](vm::ExtCFunctionHandle& handle) {
			handle.raw = 1'000'000;
		});
	}

	/// Handles a panic in VM code that holds a variant, so blocks must be released.
	i64 handleExplodeVariant(vm::ExtCContext& ctx, i64 x) {
		auto result = vm::extc::call<i64>(ctx, "explode_variant", x);
		return result.has_value() ? result.value() : 7;
	}

	/// 1 when the trace of a panic in `explode` shows it called from this native's frame.
	i64 explodeTrace(vm::ExtCContext& ctx, i64 x) {
		auto result = vm::extc::call<i64>(ctx, "explode", x);
		if (result.has_value() || !result.error().vm_stack_trace.has_value()) return 0;
		const auto& frames = result.error().vm_stack_trace.value().frames;
		const auto  at     = [&](std::string_view name) {
            return std::ranges::find_if(frames, [&](const auto& frame) {
                return frame.function_name.str() == name;
            });
		};
		const auto callee   = at("explode");
		const auto boundary = at("[native] explode_trace");
		return static_cast<i64>(
			callee != frames.end() && boundary != frames.end() && callee < boundary
		);
	}

	std::vector<vm::code::ExternalCFunction> functions() {
		return {
			VM_EXT_C_FUNC_AS("call_double", callDouble),
			VM_EXT_C_FUNC_AS("sum_doubles", sumDoubles),
			VM_EXT_C_FUNC_AS("apply_fn", applyFn),
			VM_EXT_C_FUNC_AS("apply_fn_value", applyFnValue),
			VM_EXT_C_FUNC_AS("fib_native", fibNative),
			VM_EXT_C_FUNC_AS("call_explode", callExplode),
			VM_EXT_C_FUNC_AS("fail_with_nested_panic", failWithNestedPanic),
			VM_EXT_C_FUNC_AS("handle_explode", handleExplode),
			VM_EXT_C_FUNC_AS("deep", deep),
			VM_EXT_C_FUNC_AS("wrong_arg_type", wrongArgType),
			VM_EXT_C_FUNC_AS("unknown_name", unknownName),
			VM_EXT_C_FUNC_AS("wrong_result_count", wrongResultCount),
			VM_EXT_C_FUNC_AS("wrong_result_type", wrongResultType),
			VM_EXT_C_FUNC_AS("invalid_function_value", invalidFunctionValue),
			VM_EXT_C_FUNC_AS("foreign_handle", foreignHandle),
			VM_EXT_C_FUNC_AS("invalid_handle", invalidHandle),
			VM_EXT_C_FUNC_AS("handle_explode_variant", handleExplodeVariant),
			VM_EXT_C_FUNC_AS("explode_trace", explodeTrace),
		};
	}

	/// VM types the natives above use, loaded before the natives are registered.
	constexpr std::string_view TYPES
		= "type fun: fn_i64 { i64 } { i64 }\n"
		  "type primitive: i8 1\n"
		  "type variant: num_or_flag { i64, i8 }\n";

	/// VM functions the natives above call.
	constexpr std::string_view PRELUDE = R"(

function double { i64 } -> { i64 } {
	mov_p64_p64 ret0, arg0;
	add_p64_p64 ret0, arg0;
	deinit;
	ret;
}

function explode { i64 } -> { i64 } {
	mov_p64_p64 ret0, arg0;
	div_p64_imm ret0, 0;
	deinit;
	ret;
}

function explode_variant { i64 } -> { i64 } {
	init_pany_type v, num_or_flag;
	variantSetInner_pvnt_type v, i64;
	mov_p64_p64 ret0, arg0;
	div_p64_imm ret0, 0;
	deinit;
	deinit;
	ret;
}

function fib_vm { i64 } -> { i64 } {
	init_pany_type f_ret0, i64;
	init_pany_type f_arg0, i64;
	mov_p64_p64 f_arg0, arg0;
	call_cfunc fib_native;
	mov_p64_p64 ret0, f_ret0;
	deinit;
	deinit;
	ret;
}

function deep_vm { i64 } -> { i64 } {
	init_pany_type d_ret0, i64;
	init_pany_type d_arg0, i64;
	mov_p64_p64 d_arg0, arg0;
	call_cfunc deep;
	mov_p64_p64 ret0, d_ret0;
	deinit;
	deinit;
	ret;
}
)";

	/// A `main` calling `native` with a function value of `double` (or a null one) and 21.
	std::string applyProgram(std::string_view native, bool null_function) {
		return base::strConcat(
			PRELUDE,
			"function main { i64, ptr_argv } -> { i64 } {\n"
			"	init_pany_type r0, i64;\n"
			"	init_pany_type a0, fn_i64;\n",
			null_function ? "" : "	mov_pfun_func a0, double;\n",
			"	init_pany_type a1, i64;\n"
			"	mov_p64_imm a1, 21;\n"
			"	call_cfunc ",
			native,
			";\n"
			"	output_p64 r0;\n"
			"	deinit;\n"
			"	mov_p64_imm ret0, 0;\n"
			"	deinit;\n"
			"	deinit;\n"
			"	ret;\n"
			"}\n"
		);
	}
}

namespace variant_roundtrip {
	using NumOrFlag = vm::extc::Owned<"num_or_flag">;

	std::expected<i64, vm::ExtCError> readNum(const vm::IVMValue& value) {
		auto variant = value.readData<vm::interpreted_data_variant::Variant>();
		if (!variant.has_value() || variant->alternative_index != 0)
			return std::unexpected(vm::ExtCError{ "not an i64" });
		auto inner = variant->referenced->readData<vm::interpreted_data_variant::Primitive>();
		if (!inner.has_value()) return std::unexpected(vm::ExtCError{ "unreadable i64" });
		return static_cast<i64>(inner->value);
	}

	/// Has the VM build a variant holding `x`, reads it, and returns it incremented by the VM.
	std::expected<NumOrFlag, vm::ExtCError> bump(vm::ExtCContext& ctx, i64 x) {
		EXTC_TRY(made, vm::extc::call<NumOrFlag>(ctx, "make_num", x));
		EXTC_TRY(read, readNum(made.get()));
		if (read != x) return std::unexpected(vm::ExtCError{ "make_num stored a wrong value" });
		EXTC_TRY(bumped, vm::extc::call<NumOrFlag>(ctx, "inc_num", made));
		EXTC_TRY(read_bumped, readNum(bumped.get()));
		if (read_bumped != x + 1)
			return std::unexpected(vm::ExtCError{ "inc_num stored a wrong value" });
		return bumped;
	}

	/// Passes its argument on to a VM function; the argument stays valid.
	std::expected<NumOrFlag, vm::ExtCError> forwardInc(
		vm::ExtCContext& ctx, vm::extc::Value<"num_or_flag"> value
	) {
		EXTC_TRY(before, readNum(value.value));
		EXTC_TRY(bumped, vm::extc::call<NumOrFlag>(ctx, "inc_num", value));
		EXTC_TRY(after, readNum(value.value));
		if (after != before) return std::unexpected(vm::ExtCError{ "the argument changed" });
		return bumped;
	}
}

/**
 * @brief What belongs here: calling C++ functions registered in the VM (`VM_EXT_C_FUNC`) from
 * a program, including void functions and opaque pointers to C++ objects.
 *
 * Calling functions from a shared library goes to `runtime/native/ffi/`.
 */
class VmExternCppTest: public VmRuntimeTestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS VmExternCppTest

public:
	VM_RUNTIME_TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(simple);
		TESTER_ADD_TEST(cppVectorInVm);
		TESTER_ADD_TEST(globalOpaques);
		TESTER_ADD_TEST(voidTest);
		TESTER_ADD_TEST(voidNoArgsTest);
		TESTER_ADD_TEST(conventionSelection);
		TESTER_ADD_TEST(floatTypes);
		TESTER_ADD_TEST(configRejectsNativeCalls);
		TESTER_ADD_TEST(valueConvention);
		TESTER_ADD_TEST(multiResult);
		TESTER_ADD_TEST(errorBecomesPanic);
		TESTER_ADD_TEST(cppExceptionBecomesPanic);
		TESTER_ADD_TEST(wrongResultTypePanics);
		TESTER_ADD_TEST(foreignResultPanics);
		TESTER_ADD_TEST(rawFailureWithoutError);
		TESTER_ADD_TEST(rawFailureThenOk);
		TESTER_ADD_TEST(userData);
		TESTER_ADD_TEST(rawRejectsNonTriviallyCopyable);
		TESTER_ADD_TEST(valuePassesPointer);
		TESTER_ADD_TEST(valuePassesVariant);
		TESTER_ADD_TEST(valueRejectsPointerBytes);
		TESTER_ADD_TEST(valueRejectsVariantBytes);
		TESTER_ADD_TEST(sizeMismatchRejected);
		TESTER_ADD_TEST(wrongResultCountPanics);
		TESTER_ADD_TEST(callVmByName);
		TESTER_ADD_TEST(callVmByHandleLoop);
		TESTER_ADD_TEST(callVmByFunctionValue);
		TESTER_ADD_TEST(recursiveNativeVm);
		TESTER_ADD_TEST(nestedPanicForwarded);
		TESTER_ADD_TEST(nestedPanicHandled);
		TESTER_ADD_TEST(nestedPanicThroughFail);
		TESTER_ADD_TEST(nestedPanicTrace);
		TESTER_ADD_TEST(maxNativeDepthIsError);
		TESTER_ADD_TEST(callErrors);
		TESTER_ADD_TEST(variantFromVm);
		TESTER_ADD_TEST(forwardVariantArg);
	}

private:
	void simple() {
		auto get_ext_func_program = [this]() {
			auto pid = initProcess();
			assertSucceeded(
				vm::api::loadCode(
					pid,
					{ .functions            = {},
			          .types                = {},
			          .global_data          = {},
			          .external_c_functions = { VM_EXT_C_FUNC(simple::add) },
			          .ffi_functions        = {},
			          .object_files         = {} }
				),
				"Registering the C functions"
			);
			assertSucceeded(
				vm::api::loadFiles(pid, { fs::File(path("extern_test.dbc")) }),
				"Load of 'extern_test.dbc'"
			);
			return pid;
		};

		runTestOnVm(get_ext_func_program(), { "1 2" }, { "3" });
		runTestOnVm(get_ext_func_program(), { "5 3" }, { "8" });
	}

	void cppVectorInVm() {
		auto get_ext_func_program = [this]() {
			auto pid = initProcess();
			assertSucceeded(
				vm::api::loadCode(
					pid,
					{ .functions            = {},
					  .types                = {},
					  .global_data          = {},
					  .external_c_functions = {
						  VM_EXT_C_FUNC(cpp_vector::vecSpawn),
						  VM_EXT_C_FUNC(cpp_vector::vecPushBack),
						  VM_EXT_C_FUNC(cpp_vector::vecSize),
					  },
					  .ffi_functions        = {},
					  .object_files         = {} }
				),
				"Registering the C functions"
			);
			assertSucceeded(
				vm::api::loadFiles(pid, { fs::File(path("cpp_vector_in_vm.dbc")) }),
				"Load of 'cpp_vector_in_vm.dbc'"
			);
			return pid;
		};
		runTestOnVm(get_ext_func_program(), { "123" }, { "1" });
		ASSERT_EQUAL_PRINT(cpp_vector::vec.size(), 1);
		ASSERT_EQUAL(cpp_vector::vec[0], 123);
	}

	void globalOpaques() {
		auto get_ext_func_program = [this]() {
			auto pid = initProcess();
			assertSucceeded(
				vm::api::loadCode(
					pid,
					{ .functions            = {},
					  .types                = {},
					  .global_data          = {},
					  .external_c_functions = {
						  VM_EXT_C_FUNC(global_opaque::vecPushBack),
						  VM_EXT_C_FUNC(global_opaque::vecSize),
					  },
					  .ffi_functions        = {},
					  .object_files         = {} }
				),
				"Registering the C functions"
			);
			assertSucceeded(
				vm::api::loadFiles(pid, { fs::File(path("global_opaque.dbc")) }),
				"Load of 'global_opaque.dbc'"
			);
			return pid;
		};

		vm::PID pid = get_ext_func_program();

		// Prepare the initializing argument.
		auto vm_value_response = vm::api::getVMValue(pid, "opaque_ptr");
		assertSucceeded(vm_value_response, "Reading the global 'opaque_ptr'");
		auto  vm_value   = std::move(vm_value_response->vm_value);
		auto* vector_ptr = &global_opaque::vec;
		vm_value->writeBytes(vector_ptr);

		// Initialize the global vector pointer
		assertSucceeded(
			vm::api::runFunction(pid, "initialize_vector", { vm_value.refMut() }),
			"Running initialize_vector"
		);
		assertSucceeded(vm::api::join(pid), "Joining initialize_vector");

		assertSucceeded(vm::api::freeVMValue(pid, vm_value.refMut()), "freeVMValue");

		runTestOnVm(pid, { "1 2 3" }, { "3" });
		ASSERT_EQUAL_PRINT(global_opaque::vec.size(), 3);
		ASSERT_EQUAL(global_opaque::vec[0], 1);
		ASSERT_EQUAL(global_opaque::vec[1], 2);
		ASSERT_EQUAL(global_opaque::vec[2], 3);
	}

	void voidTest() {
		auto get_ext_func_program = [this]() {
			auto pid = initProcess();
			assertSucceeded(
				vm::api::loadCode(
					pid,
					{ .functions            = {},
					  .types                = {},
					  .global_data          = {},
					  .external_c_functions = {
						  VM_EXT_C_FUNC_AS("void_tester", void_func::voidTester),
					  },
					  .ffi_functions        = {},
					  .object_files         = {} }
				),
				"Registering the C functions"
			);
			assertSucceeded(
				vm::api::loadFiles(pid, { fs::File(path("void_func_test.dbc")) }),
				"Load of 'void_func_test.dbc'"
			);
			return pid;
		};
		runTestOnVm(get_ext_func_program(), { "456" }, {});
		ASSERT_EQUAL(void_func::global_value, 456);
	}

	void voidNoArgsTest() {
		auto get_ext_func_program = [this]() {
			auto pid = initProcess();
			assertSucceeded(
				vm::api::loadCode(
					pid,
					{ .functions            = {},
					  .types                = {},
					  .global_data          = {},
					  .external_c_functions = {
						  VM_EXT_C_FUNC_AS("void_no_args", void_func::voidNoArgs),
					  },
					  .ffi_functions        = {},
					  .object_files         = {} }
				),
				"Registering the C functions"
			);
			assertSucceeded(
				vm::api::loadFiles(pid, { fs::File(path("void_no_args.dbc")) }),
				"Load of 'void_no_args.dbc'"
			);
			return pid;
		};
		runTestOnVm(get_ext_func_program(), {}, {});
		ASSERT_EQUAL(void_func::counter, 3);
	}

	/**
	 * @brief A program calling `native` with the immediate `args` (all `i64`) and printing its
	 * `result_count` results (all `i64`).
	 */
	static fs::File callProgram(
		std::string_view native,
		usize            result_count,
		std::vector<i64> args,
		std::string_view prelude = ""
	) {
		std::string body
			= base::strConcat(prelude, "function main { i64, ptr_argv } -> { i64 } {\n");
		for (usize i = 0; i < result_count; i++)
			body += base::strConcat("    init_pany_type r", i, ", i64;\n");
		for (usize i = 0; i < args.size(); i++) {
			body += base::strConcat("    init_pany_type a", i, ", i64;\n");
			body += base::strConcat("    mov_p64_imm a", i, ", ", args[i], ";\n");
		}
		body += base::strConcat("    call_cfunc ", native, ";\n");
		for (usize i = 0; i < result_count; i++)
			body += base::strConcat("    output_p64 r", i, ";\n");
		for (usize i = 0; i < result_count; i++) body += "    deinit;\n";
		body += "    mov_p64_imm ret0, 0;\n    deinit;\n    deinit;\n    ret;\n}\n";
		return inlineDbc(native, body);
	}

	vm::PID loadWith(
		std::vector<vm::code::ExternalCFunction> functions,
		const fs::File&                          program,
		base::Optional<fs::File>                 types = {}
	) {
		auto pid = initProcess();
		if_opt_some(types, types_file) {
			assertSucceeded(vm::api::loadFiles(pid, { types_file }), "Loading the types");
		}
		assertSucceeded(
			vm::api::loadCode(
				pid,
				{ .functions            = {},
		          .types                = {},
		          .global_data          = {},
		          .external_c_functions = std::move(functions),
		          .ffi_functions        = {},
		          .object_files         = {} }
			),
			"Registering the C functions"
		);
		assertSucceeded(vm::api::loadFiles(pid, { program }), "Loading the program");
		return pid;
	}

	/// A program calling a native is rejected by the configs that forbid what VM calls can do.
	void configRejectsNativeCalls() {
		vm::api::ExecutionConfig read_only;
		read_only.read_only = true;
		vm::api::ExecutionConfig single_thread;
		single_thread.single_thread = true;
		for (const auto& [config, flag]:
		     { std::pair{ read_only, "read_only" }, std::pair{ single_thread, "single_thread" } }) {
			auto pid = initProcess(process_config, config);
			assertSucceeded(
				vm::api::loadCode(
					pid,
					{ .functions            = {},
			          .types                = {},
			          .global_data          = {},
			          .external_c_functions = { VM_EXT_C_FUNC(simple::add) },
			          .ffi_functions        = {},
			          .object_files         = {} }
				),
				"Registering the C functions"
			);
			auto loaded = vm::api::loadFiles(pid, { callProgram("add", 1, { 1, 2 }) });
			ASSERT_NO_VALUE(loaded);
			const auto& why = std::get<vm::api::LoadProgramError>(loaded.error()).why;
			assertTrue(why.find(flag) != std::string::npos, base::strConcat("Not found: ", flag));
			assertSucceeded(vm::api::kill(pid), "Killing the process");
		}
	}

	/// `double` and `float` map to `f64` and `f32`.
	void floatTypes() {
		const auto types
			= inlineDbc("float_types", "type primitive: f64 8\ntype primitive: f32 4\n");
		const auto program = inlineDbc(
			"sum_floats",
			"function main { i64, ptr_argv } -> { i64 } {\n"
			"    init_pany_type r0, i64;\n"
			"    init_pany_type a0, f64;\n"
			"    mov_p64_imm a0, 2.5;\n"
			"    init_pany_type a1, f32;\n"
			"    mov_p32_imm a1, 1.5f32;\n"
			"    call_cfunc sum_floats;\n"
			"    output_p64 r0;\n"
			"    deinit;\n"
			"    mov_p64_imm ret0, 0;\n"
			"    deinit;\n"
			"    deinit;\n"
			"    ret;\n"
			"}\n"
		);
		runTestOnVm(
			loadWith({ VM_EXT_C_FUNC_AS("sum_floats", hybrid::sumFloats) }, program, types),
			{},
			{ "40" }
		);
	}

	/// Typed functions use the raw convention, unless a parameter is a `Value`.
	void conventionSelection() {
		ASSERT_TRUE(
			std::holds_alternative<Ref<vm::ExtCRawFunction>>(VM_EXT_C_FUNC(simple::add).function)
		);
		ASSERT_TRUE(std::holds_alternative<Ref<vm::ExtCValueFunction>>(
			VM_EXT_C_FUNC(hybrid::addValue).function
		));
	}

	void valueConvention() {
		runTestOnVm(
			loadWith(
				{ VM_EXT_C_FUNC_AS("add_value", hybrid::addValue) },
				callProgram("add_value", 1, { 40, 2 })
			),
			{},
			{ "42" }
		);
	}

	void multiResult() {
		runTestOnVm(
			loadWith(
				{ VM_EXT_C_FUNC_AS("div_mod", hybrid::divMod) }, callProgram("div_mod", 2, { 17, 5 })
			),
			{},
			{ "32" }
		);
		runTestOnVm(
			loadWith(
				{ VM_EXT_C_FUNC_AS("div_mod_value", hybrid::divModValue) },
				callProgram("div_mod_value", 2, { 17, 5 })
			),
			{},
			{ "32" }
		);
	}

	void errorBecomesPanic() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ VM_EXT_C_FUNC_AS("fail_raw", hybrid::failRaw) }, callProgram("fail_raw", 1, { 1 })
			)),
			"'fail_raw': boom raw"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ VM_EXT_C_FUNC_AS("fail_value", hybrid::failValue) },
				callProgram("fail_value", 1, { 1 })
			)),
			"'fail_value': boom value"
		);
	}

	void cppExceptionBecomesPanic() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ VM_EXT_C_FUNC_AS("throwing", hybrid::throwing) }, callProgram("throwing", 1, { 1 })
			)),
			"C++ exception: oops"
		);
	}

	vm::code::ExternalCFunction handWritten(
		std::string_view                  name,
		vm::ExtCFunction                  function,
		std::vector<vm::code::Identifier> parameters,
		std::vector<vm::code::Identifier> results         = { base::StrID("i64") },
		std::vector<usize>                parameter_sizes = {},
		std::vector<usize>                result_sizes    = {}
	) {
		return { .name      = vm::code::Identifier(base::StrID(std::string(name))),
			     .function  = function,
			     .user_data = nullptr,
			     .signature
			     = { .result_types = std::move(results), .parameters = std::move(parameters) },
			     .parameter_sizes = std::move(parameter_sizes),
			     .result_sizes    = std::move(result_sizes) };
	}

	/// Loads `function` alone, after `types`, which must fail, and returns why.
	std::string loadError(vm::code::ExternalCFunction function, base::Optional<fs::File> types = {}) {
		auto pid = initProcess();
		if_opt_some(types, types_file) {
			assertSucceeded(vm::api::loadFiles(pid, { types_file }), "Loading the types");
		}
		auto loaded = vm::api::loadCode(
			pid,
			{ .functions            = {},
		      .types                = {},
		      .global_data          = {},
		      .external_c_functions = { std::move(function) },
		      .ffi_functions        = {},
		      .object_files         = {} }
		);
		assertSucceeded(vm::api::kill(pid), "Killing the process");
		assertTrue(!loaded.has_value(), "Loading succeeded");
		return vm::api::errorToString(loaded.error());
	}

	/// A VM pointer goes through the value convention as an argument and as a result.
	void valuePassesPointer() {
		const vm::code::Identifier ptr_i64(base::StrID("ptr_i64"));
		runTestOnVm(
			loadWith(
				{ handWritten("copy_pointer", &hybrid::copyArg, { ptr_i64 }, { ptr_i64 }) },
				inlineDbc("copy_pointer", hybrid::pointerProgram("copy_pointer", "ptr_i64"))
			),
			{},
			{ "42" }
		);
		runTestOnVm(
			loadWith(
				{ VM_EXT_C_FUNC_AS("read_through", hybrid::readThrough) },
				inlineDbc("read_through", hybrid::pointerProgram("read_through", "i64"))
			),
			{},
			{ "42" }
		);
	}

	/// A variant, whose payload lives in a child block, goes through the value convention.
	void valuePassesVariant() {
		const vm::code::Identifier num_or_flag(base::StrID("num_or_flag"));
		runTestOnVm(
			loadWith(
				{ handWritten("copy_variant", &hybrid::copyArg, { num_or_flag }, { num_or_flag }) },
				inlineDbc("copy_variant", hybrid::VARIANT_PROGRAM),
				inlineDbc("variant_types", hybrid::VARIANT_TYPES)
			),
			{},
			{ "42" }
		);
	}

	/// A VM pointer never has a C++ size, so the byte rule must be checked first to name the fix.
	void valueRejectsPointerBytes() {
		const vm::code::Identifier pointer(base::StrID("ptr_i64"));
		const vm::code::Identifier int64(base::StrID("i64"));
		ASSERT_TRUE(
			loadError(handWritten("as_bytes", &hybrid::copyArg, { pointer }, { int64 }, { 8 }, {}))
				.contains("parameter 0 has the type 'ptr_i64', which this VM cannot pass as bytes")
		);
	}

	/// C++ types are copied as bytes in the value convention too, so the backend's rule applies.
	/// A variant has a size in bytes, so only the rule stops a C++ type of the same size.
	void valueRejectsVariantBytes() {
		const vm::code::Identifier variant(base::StrID("num_or_flag"));
		const vm::code::Identifier int64(base::StrID("i64"));
		const auto                 types = inlineDbc("variant_types", hybrid::VARIANT_TYPES);
		ASSERT_TRUE(
			loadError(
				handWritten("as_bytes", &hybrid::copyArg, { variant }, { int64 }, { 9 }, {}), types
			)
				.contains(
					"parameter 0 has the type 'num_or_flag', which this VM cannot pass as bytes"
				)
		);
		ASSERT_TRUE(
			loadError(
				handWritten("as_bytes", &hybrid::copyArg, { int64 }, { variant }, {}, { 9 }), types
			)
				.contains("result 0 has the type 'num_or_flag', which this VM cannot pass as bytes")
		);
	}

	void sizeMismatchRejected() {
		const vm::code::Identifier int64(base::StrID("i64"));
		ASSERT_TRUE(
			loadError(handWritten("small", &hybrid::takesPointer, { int64 }, { int64 }, { 4 }, {}))
				.contains("the C++ type of size 4 does not match the VM type 'i64'")
		);
	}

	void wrongResultCountPanics() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ handWritten("no_results", &hybrid::noResults, {}) },
				callProgram("no_results", 1, {})
			)),
			"returned 0 results, expected 1"
		);
	}

	void wrongResultTypePanics() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ handWritten("wrong_type", &hybrid::wrongResultType, {}) },
				callProgram("wrong_type", 1, {})
			)),
			"result 0 has type 'i32', expected 'i64'"
		);
	}

	/// A result the VM did not create is refused with a panic, not a crash.
	void foreignResultPanics() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ handWritten("foreign", &hybrid::foreignResult, {}) }, callProgram("foreign", 1, {})
			)),
			"result 0 does not belong to this process"
		);
	}

	/// A raw function that fails without `ExtCContext::fail` still panics.
	void rawFailureWithoutError() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ handWritten("fails", &hybrid::failsWithoutError, {}) }, callProgram("fails", 1, {})
			)),
			"'fails': failed without an error"
		);
	}

	/// An error passed to `ExtCContext::fail` panics even if the function returns `Ok`.
	void rawFailureThenOk() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ handWritten("fails_then_ok", &hybrid::failsThenOk, {}) },
				callProgram("fails_then_ok", 1, {})
			)),
			"'fails_then_ok': not lost"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				{ handWritten("fails_then_returns", &hybrid::failsThenReturns, {}) },
				callProgram("fails_then_returns", 1, {})
			)),
			"'fails_then_returns': not lost either"
		);
	}

	void userData() {
		i64 value = 77;
		runTestOnVm(
			loadWith(
				{ vm::extc::function<&hybrid::readUserData>(base::StrID("read_user_data"), &value) },
				callProgram("read_user_data", 1, {})
			),
			{},
			{ "77" }
		);
	}

	/// The raw convention copies bytes, so it cannot take a VM pointer.
	void rawRejectsNonTriviallyCopyable() {
		const auto error = loadError(
			handWritten("takes_pointer", &hybrid::takesPointer, { base::StrID("ptr_i64") })
		);
		ASSERT_TRUE(error.contains("which this VM cannot pass as bytes"));
	}

	static fs::File reentrantTypes() { return inlineDbc("reentrant_types", reentrant::TYPES); }

	vm::PID loadReentrant(std::string_view native, std::vector<i64> args) {
		return loadWith(
			reentrant::functions(),
			callProgram(native, 1, std::move(args), reentrant::PRELUDE),
			reentrantTypes()
		);
	}

	void callVmByName() { runTestOnVm(loadReentrant("call_double", { 21 }), {}, { "42" }); }

	void callVmByHandleLoop() { runTestOnVm(loadReentrant("sum_doubles", { 10 }), {}, { "110" }); }

	/// A function value, passed as bytes (raw convention) and as a VMValue.
	void callVmByFunctionValue() {
		for (std::string_view native: { "apply_fn", "apply_fn_value" }) {
			runTestOnVm(
				loadWith(
					reentrant::functions(),
					inlineDbc(native, reentrant::applyProgram(native, false)),
					reentrantTypes()
				),
				{},
				{ "42" }
			);
		}
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadWith(
				reentrant::functions(),
				inlineDbc("apply_null", reentrant::applyProgram("apply_fn", true)),
				reentrantTypes()
			)),
			"calling a null function value"
		);
	}

	/// Native and VM functions calling each other, many levels deep.
	void recursiveNativeVm() { runTestOnVm(loadReentrant("fib_native", { 10 }), {}, { "55" }); }

	/// A panic in VM code a native called and passed on stays the original panic.
	void nestedPanicForwarded() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("call_explode", { 1 })),
			vm::exceptions::VMZeroDivisionException::ERR_MSG
		);
	}

	/// A nested panic given to `fail` in the value convention passes on as the original panic,
	/// without the native's name in front of its message.
	void nestedPanicThroughFail() {
		const auto run    = runTestOnVmGetResult(loadReentrant("fail_with_nested_panic", { 1 }));
		const auto status = vm::api::getExecutionStatus(run.pid);
		assertSucceeded(vm::api::kill(run.pid), "kill");
		assertSucceeded(status, "getExecutionStatus");
		const auto* panicked = std::get_if<vm::api::ExecutionPanicked>(&status.value());
		ASSERT_TRUE(panicked != nullptr);
		ASSERT_EQUAL(panicked->error_message, vm::exceptions::VMZeroDivisionException::ERR_MSG);
	}

	/// A native can handle such a panic and go on; the frames of the failed call are released.
	void nestedPanicHandled() {
		runTestOnVm(loadReentrant("handle_explode", { 1 }), {}, { "7" });
		runTestOnVm(loadReentrant("handle_explode_variant", { 1 }), {}, { "7" });
	}

	/// The trace of a nested panic has the called function above the native's boundary frame.
	void nestedPanicTrace() { runTestOnVm(loadReentrant("explode_trace", { 1 }), {}, { "1" }); }

	void maxNativeDepthIsError() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("deep", { 0 })),
			"nested calls from external C functions"
		);
	}

	/// A native gets a variant made by a VM function, reads it, passes it to another VM function
	/// and returns that one's result.
	void variantFromVm() {
		ASSERT_TRUE(std::holds_alternative<Ref<vm::ExtCValueFunction>>(
			VM_EXT_C_FUNC(variant_roundtrip::bump).function
		));
		runTestOnVm(
			loadWith(
				{ VM_EXT_C_FUNC(variant_roundtrip::bump) },
				fs::File(path("variant_roundtrip.dbc")),
				fs::File(path("variant_helpers.dbc"))
			),
			{ "41" },
			{ "42" }
		);
	}

	/// A native passes a variant it was given on to a VM function.
	void forwardVariantArg() {
		runTestOnVm(
			loadWith(
				{ VM_EXT_C_FUNC_AS("forward_inc", variant_roundtrip::forwardInc) },
				fs::File(path("variant_forward.dbc")),
				fs::File(path("variant_helpers.dbc"))
			),
			{ "41" },
			{ "42" }
		);
	}

	void callErrors() {
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("wrong_arg_type", { 1 })),
			"argument 0 of 'double' has type 'i32', expected 'i64'"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("unknown_name", { 1 })),
			"no VM function named 'no_such_function'"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("wrong_result_count", { 1 })),
			"the VM function returned 1 results, expected 2"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("wrong_result_type", { 1 })),
			"result 0 of the VM function has type 'i64', expected 'i32'"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("invalid_function_value", { 1 })),
			"calling an invalid function value"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("foreign_handle", { 1 })),
			"the function handle belongs to another process"
		);
		assertExecutionPanickedWithAndKill(
			runTestOnVmGetResult(loadReentrant("invalid_handle", { 1 })),
			"calling an invalid function handle"
		);
	}
};

TESTER_COMMON_MAIN("/src/vm/tests/runtime/native/extern_c/");
