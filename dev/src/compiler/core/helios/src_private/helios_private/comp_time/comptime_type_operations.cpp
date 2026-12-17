// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file comptime_type_operations.cpp
 * @brief Implementation of Native/External functions for Compile-Time-Evaluations of meta types.
 *
 * This file defines the interface that allows the DVM to interact directly with the compiler.
 * Performing calls to the type system etc.
 *
 * Some important notes:
 * 1. Type Construction: Provides primitives to create modified types (Box, Ref, Mut, Imm)
 *    and composite types (Tuples, Variants, Functions) during CTE.
 * 2. Builder Patterns: Due to the VM's limitations or supporting variadic type arguments, composite
 * 	  types are constructed using stateful "Builder" objects via a sequence of calls (New -> Push ->
 *    ... -> Finalize).
 * 3. Opaque Pointers: Manages the passing of raw C++ pointers (`tsh::ValueType*`, builders)
 *    through the VM as `opaque_ptr` types.
 */
#include "comptime_type_operations.hpp"

#include "meta_type_memory_manager.hpp"

#include <helios/symbols/lang_primitives.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/value_type.hpp>
#include <tsl/queries.hpp>
#include <tsl/type_layout.hpp>

#include <base/types/bits_and_bytes.hpp>

#include <query_framework/context/context.hpp>

#include <vm/bytecode/extern_c_function.hpp>
#include <vm/bytecode/instructions.hpp>

namespace compiler::helios::comptime_ops {
	namespace {
		/**
		 * @brief Builders for constructing types with a variadic number of subtypes.
		 * Since DVM doesn't support functions taking a variadic number of arguments, complex types
		 * (with an arbitrary number of arguments) are built with help of builders.
		 * They are used as follows:
		 *	```
		 *	builder_ptr = comptime_X_builder_new()
		 *	comptime_X_builder_push(builder_ptr, type_ptr)
		 *	(...)
		 *	comptime_X_builder_push(builder_ptr, type_ptr)
		 *	new_type_ptr = comptime_X_builder_finalize(builder_ptr)
		 *	```
		 */
		struct VariantTypeBuilder {
			std::vector<tsh::ValueType<>> subtypes;

			tsh::ValueType<> finalize(query::Context& ctx) {
				return tsh::ValueType<>::direct(ctx.query<tsh::QueryVariantType>({ subtypes }));
			}
		};

		struct TupleTypeBuilder {
			std::vector<tsh::ValueType<>> subtypes;

			tsh::ValueType<> finalize(query::Context& ctx) {
				return tsh::ValueType<>::direct(ctx.query<tsh::QueryTupleType>({ subtypes }));
			}
		};
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_box,
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = type_ptr->toBox();
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_ref,
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = type_ptr->toRef(tsh::ViewAccess::ReadOnly);
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_ref_mut,
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = type_ptr->toRef(tsh::ViewAccess::ReadWrite);
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_ptr,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QueryPointerType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadOnly }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_ptr_mut,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QueryPointerType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadWrite }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_optional,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(getOptionalType(*ctx_ptr, *type_ptr));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_many_ptr,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QueryManyPointerType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadOnly }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_many_ptr_mut,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QueryManyPointerType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadWrite }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_cptr,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QueryCPointerType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadOnly }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_cptr_mut,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QueryCPointerType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadWrite }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_slice,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QuerySliceType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadOnly }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_create_slice_mut,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		auto new_type = tsh::ValueType<>::direct(ctx_ptr->query<tsh::QuerySliceType>(
			{ .pointee = *type_ptr, .access = tsh::ViewAccess::ReadWrite }
		));
		return MetaTypeMemoryManager::instance().allocateType(new_type);
	}

	DEF_VM_EXT_C_FUNC(TupleTypeBuilder*, "opaque_ptr", comptime_tuple_builder_new) {
		auto* builder = new TupleTypeBuilder();
		return builder;
	}

	DEF_VM_EXT_C_FUNC(
		void,
		"void",
		comptime_tuple_builder_push,
		(TupleTypeBuilder*, "opaque_ptr", builder_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		builder_ptr->subtypes.push_back(*type_ptr);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_tuple_builder_finalize,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(TupleTypeBuilder*, "opaque_ptr", builder_ptr)
	) {
		auto tuple_type = builder_ptr->finalize(*ctx_ptr);
		delete builder_ptr;
		return MetaTypeMemoryManager::instance().allocateType(tuple_type);
	}

	DEF_VM_EXT_C_FUNC(VariantTypeBuilder*, "opaque_ptr", comptime_variant_builder_new) {
		auto* builder = new VariantTypeBuilder();
		return builder;
	}

	DEF_VM_EXT_C_FUNC(
		void,
		"void",
		comptime_variant_builder_push,
		(VariantTypeBuilder*, "opaque_ptr", builder_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		builder_ptr->subtypes.push_back(*type_ptr);
	}

	DEF_VM_EXT_C_FUNC(
		tsh::ValueType<>*,
		"opaque_ptr",
		comptime_variant_builder_finalize,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(VariantTypeBuilder*, "opaque_ptr", builder_ptr)
	) {
		auto variant_type = builder_ptr->finalize(*ctx_ptr);
		delete builder_ptr;
		return MetaTypeMemoryManager::instance().allocateType(variant_type);
	}

	DEF_VM_EXT_C_FUNC(
		i64,
		"i64",
		comptime_size_of,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		const auto& layout = ctx_ptr->query<tsl::QueryValueTypeLayout>(*type_ptr)->valueOrThrow();
		return base::safeIntConv<i64>(base::bits2bytesRoundUp(layout.getSize()).asInt());
	}

	DEF_VM_EXT_C_FUNC(
		i64,
		"i64",
		comptime_align_of,
		(query::Context*, "opaque_ptr", ctx_ptr),
		(tsh::ValueType<>*, "opaque_ptr", type_ptr)
	) {
		const auto& layout = ctx_ptr->query<tsl::QueryValueTypeLayout>(*type_ptr)->valueOrThrow();
		return base::safeIntConv<i64>(layout.getAlignment().asInt());
	}

	DEF_VM_EXT_C_FUNC(
		bool,
		"i8",
		comptime_types_equal,
		(tsh::ValueType<>*, "opaque_ptr", left),
		(tsh::ValueType<>*, "opaque_ptr", right)
	) {
		return *left == *right;
	}

	DEF_VM_EXT_C_FUNC(
		bool,
		"i8",
		comptime_types_not_equal,
		(tsh::ValueType<>*, "opaque_ptr", left),
		(tsh::ValueType<>*, "opaque_ptr", right)
	) {
		return *left != *right;
	}

	namespace {
		std::vector<vm::code::ExternalCFunction> getComptimeTypeExternOperations(vm::PID pid) {
			return {
				VM_INSTANCE_EXT_C_FUNC(comptime_create_box, comptime_create_box, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_ref, comptime_create_ref, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_ref_mut, comptime_create_ref_mut, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_ptr, comptime_create_ptr, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_ptr_mut, comptime_create_ptr_mut, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_many_ptr, comptime_create_many_ptr, pid),
				VM_INSTANCE_EXT_C_FUNC(
					comptime_create_many_ptr_mut, comptime_create_many_ptr_mut, pid
				),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_cptr, comptime_create_cptr, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_cptr_mut, comptime_create_cptr_mut, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_slice, comptime_create_slice, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_slice_mut, comptime_create_slice_mut, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_create_optional, comptime_create_optional, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_size_of, comptime_size_of, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_align_of, comptime_align_of, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_tuple_builder_new, comptime_tuple_builder_new, pid),
				VM_INSTANCE_EXT_C_FUNC(
					comptime_tuple_builder_push, comptime_tuple_builder_push, pid
				),
				VM_INSTANCE_EXT_C_FUNC(
					comptime_tuple_builder_finalize, comptime_tuple_builder_finalize, pid
				),
				VM_INSTANCE_EXT_C_FUNC(
					comptime_variant_builder_new, comptime_variant_builder_new, pid
				),
				VM_INSTANCE_EXT_C_FUNC(
					comptime_variant_builder_push, comptime_variant_builder_push, pid
				),
				VM_INSTANCE_EXT_C_FUNC(
					comptime_variant_builder_finalize, comptime_variant_builder_finalize, pid
				),
				VM_INSTANCE_EXT_C_FUNC(comptime_types_equal, comptime_types_equal, pid),
				VM_INSTANCE_EXT_C_FUNC(comptime_types_not_equal, comptime_types_not_equal, pid),
			};
		}
	}

	vm::code::CodeCollection getComptimeTypeOperations(vm::PID pid) {
		// A global storing an opaque pointer to `query::Context` needed for performing type
		// system calls during DVM evaluation.
		vm::code::GlobalData context_global;
		context_global.name = base::StrID("comptime_query_ctx"),
		context_global.type = base::StrID("opaque_ptr");

		// A function used for initializing the global context pointer. Called by the comptime
		// VM instance, before comptime operations. Takes in an opaque pointer storing the
		// `query::Context*` and sets the value of the global context pointer. The function looks as
		// follows:
		//
		// function comptime_set_ctx { opaque_ptr } -> void {
		// 		mov_popq_popq comptime_query_ctx, arg0;
		// 		ret;
		// }
		vm::code::Instruction mov_popq_popq = vm::code::instructions::Op_mov_popq_popq(
			vm::opargs::PlaceOpq(context_global.name), vm::opargs::PlaceOpq(base::StrID("arg0"))
		);
		vm::code::Instruction ret = vm::code::instructions::Op_ret{};

		vm::code::Function init_global_context;
		init_global_context.name = base::StrID("comptime_set_ctx");
		init_global_context.body = { mov_popq_popq, ret };
		init_global_context.signature
		    = { .result_types = {}, .parameters = { base::StrID("opaque_ptr") } };

		return {
			.functions            = { init_global_context },
			.types                = {},
			.global_data          = { context_global },
			.external_c_functions = getComptimeTypeExternOperations(pid),
			.ffi_functions        = {},
			.object_files         = {},
		};
	}
}
