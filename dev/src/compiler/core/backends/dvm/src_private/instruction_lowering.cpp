// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "debug_info_utils.hpp"
#include "dvm_value.hpp"
#include "function_lowering_context.hpp"
#include "operations/dvm_operation.hpp"
#include "operations/instruction_lowerer.hpp"

#include <lir/lir_structure/lir_structure.hpp>
#include <program_lowering_context.hpp>

#include <logger/logger.hpp>

#include <vm/bytecode/builders/instruction_builder.hpp>
#include <vm/bytecode/opcode_args.hpp>

using namespace compiler::backend_vm::internal;
using namespace vm::code;
using namespace compiler;
using namespace vm::code::builders;

void FunctionLoweringContext::pushInstruction(const lir::Instruction& lir_instruction) {
	pushInitsForInstr(lir_instruction.scope_flags);
	const auto first_instruction = instructionsCount();

	DVMOperation       dvm_operation = lirInstrToDVMOperation(*this, lir_instruction);
	InstructionLowerer instr_lowerer(this);
	VISIT(dvm_operation, op, instr_lowerer.lower(op));

	// An instruction which lowers to nothing (like `ZeroInitialize`, done by the `init` already)
	// has no position of its own. Otherwise it would take the position of the next instruction,
	// and the debugger could not stop on the line that instruction belongs to.
	if_opt_some(fun_di_builder_opt, builder) {
		if_opt_some(lir_instruction.metadata.position, pos) {
			if (instructionsCount() > first_instruction)
				builder.addInstruction(first_instruction, mapDIPosition(pos));
		}
	}
	// Clean all of the temporaries created by `pushTempLocal` while lowering this instruction.
	cleanUpRegisteredTemps();
	pushDeinitsForInstr(lir_instruction.scope_flags, instr_lowerer.pushed_deinits_for_instr);
}

void FunctionLoweringContext::pushTerminator(const lir::Instruction& lir_terminator) {
	// No `Comment` before the terminator: a `.dbc` file keeps comments only as text, so a loaded
	// function has none, and every debug info instruction index after one would be off by one.
	pushInstruction(lir_terminator);
}

DVMPlace compiler::backend_vm::internal::FunctionLoweringContext::pushTempLocal(
	const vm::code::TypeOfData& type, base::Optional<std::string_view> name_hint, bool tracked
) {
	auto name       = base::strConcat(name_hint.copyValueOr("temp"), next_temp_id++);
	auto temp_local = DVMPlace(base::StrID(name), type, DVMPlace::AccessKind::Direct);
	if (tracked) current_temp_count++;

	pushInstruction(
		{
			OpKind::init,
			temp_local.asAnyArgument(),
			vm::opargs::Type(typeName(type)),
		}
	);
	return temp_local;
}

void FunctionLoweringContext::cleanUpRegisteredTemps() {
	for (; current_temp_count > 0; current_temp_count--)
		pushInstruction({ vm::code::instructions::Op_deinit() });
}
