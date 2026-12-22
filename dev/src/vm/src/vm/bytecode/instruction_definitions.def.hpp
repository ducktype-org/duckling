// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file instruction_definitions.def.hpp
 * @brief Contains definitions of all high bytecode instructions. Can be used for generating
 * repetitive code based on list of instructions.
 *
 * you can just define `HANDLE_INSTR` macro and include this
 * header like so:
 * ```cpp
 *  constexpr usize countHighInstructions() {
 *  	usize count = 0;
 *		#define HANDLE_INSTR(i) count++;
 * 		#include "instruction_definitions.def.hpp"
 * 		#undef HANDLE_INSTR
 * 		return count;
 * 	}
 * ```
 * This above function just counts the instructions, but the possibilities are endless.
 *
 * There are other macros for cases where you want to know
 * what arguments the instruction has - HANDLE_INSTR_#ARGS,
 * where # is the number of arguments.
 * You can define them similarly to the above example.
 *
 * You can also override the `DEF_INSTR` macro for
 * even higher control.
 */

#ifndef HANDLE_INSTR
	#define DEFAULT_HANDLE_INSTR
	#define HANDLE_INSTR(instr)
#endif

#ifndef HANDLE_INSTR_ARGS
	#define DEFAULT_HANDLE_INSTR_ARGS
	#define HANDLE_INSTR_ARGS(instr, ...) HANDLE_INSTR(instr)
#endif

#ifndef DEF_INSTR
	#define DEFAULT_DEF_INSTR
	#define DEF_INSTR(...) HANDLE_INSTR_ARGS(__VA_ARGS__)
#endif


// ========= MOV OPERATIONS ========

DEF_INSTR(mov_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mov_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(cmov_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(cmov_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))

DEF_INSTR(mov_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mov_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(cmov_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(cmov_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))

DEF_INSTR(mov_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mov_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(cmov_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(cmov_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))

DEF_INSTR(mov_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mov_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(cmov_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(cmov_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mov_pptr_pptr, (vm::opargs::PlacePtr, dst), (vm::opargs::PlacePtr, src))
DEF_INSTR(mov_pste_pste, (vm::opargs::PlaceStructure, dst), (vm::opargs::PlaceStructure, src))
DEF_INSTR(mov_pfst_pfst, (vm::opargs::PlaceFSTable, dst), (vm::opargs::PlaceFSTable, src))
DEF_INSTR(mov_pvnt_pvnt, (vm::opargs::PlaceVnt, dst), (vm::opargs::PlaceVnt, src))

// does a shallow pointer copy

// sets pointer to null
DEF_INSTR(setNull_pptr, (vm::opargs::PlacePtr, dst))

// Copies an opaque value
DEF_INSTR(mov_popq_popq, (vm::opargs::PlaceOpq, dst), (vm::opargs::PlaceOpq, src))


// ========= SIGNED INTEGER ARITHMETIC OPERATIONS ========

DEF_INSTR(add_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(add_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(sub_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(sub_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mul_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(mul_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(div_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(div_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mod_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(mod_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(neg_p64, (vm::opargs::Place64, dst))

DEF_INSTR(add_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(add_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(sub_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(sub_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mul_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(mul_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(div_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(div_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mod_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(mod_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(neg_p32, (vm::opargs::Place32, dst))

DEF_INSTR(add_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(add_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(sub_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(sub_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mul_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(mul_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(div_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(div_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mod_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(mod_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(neg_p16, (vm::opargs::Place16, dst))

DEF_INSTR(add_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(add_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(sub_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(sub_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mul_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(mul_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(div_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(div_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(mod_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(mod_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(neg_p8, (vm::opargs::Place8, dst))

// ========= UNSIGNED INTEGER ARITHMETIC OPERATIONS ========
DEF_INSTR(umul_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(umul_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(umod_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(umod_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(udiv_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(udiv_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))

DEF_INSTR(umul_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(umul_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(umod_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(umod_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(udiv_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(udiv_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))

DEF_INSTR(umul_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(umul_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(umod_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(umod_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(udiv_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(udiv_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))

DEF_INSTR(umul_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(umul_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(umod_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(umod_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(udiv_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(udiv_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))

// ========= FLOATING POINT OPERATIONS ========
DEF_INSTR(fadd_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(fadd_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fsub_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(fsub_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fmul_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(fmul_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fdiv_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(fdiv_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fneg_p64, (vm::opargs::Place64, dst))

DEF_INSTR(fadd_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(fadd_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fsub_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(fsub_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fmul_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(fmul_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fdiv_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(fdiv_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(fneg_p32, (vm::opargs::Place32, dst))

// ========= BOOLEAN OPERATIONS ========

// Evaluate logical operations (AND, OR, etc.) on operands as booleans (non-zero = true)
// Result is 0 or 1 stored in the first argument

DEF_INSTR(logAnd_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(logAnd_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))

DEF_INSTR(logOr_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(logOr_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))

DEF_INSTR(logXor_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(logXor_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))

DEF_INSTR(logNot_p8, (vm::opargs::Place8, dst))

// ========= BITWISE OPERATIONS ========

// 64-bit Bitwise Operations
DEF_INSTR(bitAnd_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(bitAnd_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitOr_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(bitOr_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitXor_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(bitXor_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shl_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(shl_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shr_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(shr_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(ashr_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(ashr_p64_imm, (vm::opargs::Place64, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitNot_p64, (vm::opargs::Place64, dst))

// 32-bit Bitwise Operations
DEF_INSTR(bitAnd_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(bitAnd_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitOr_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(bitOr_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitXor_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(bitXor_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shl_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(shl_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shr_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(shr_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(ashr_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(ashr_p32_imm, (vm::opargs::Place32, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitNot_p32, (vm::opargs::Place32, dst))

// 16-bit Bitwise Operations
DEF_INSTR(bitAnd_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(bitAnd_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitOr_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(bitOr_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitXor_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(bitXor_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shl_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(shl_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shr_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(shr_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(ashr_p16_p16, (vm::opargs::Place16, dst), (vm::opargs::Place16, src))
DEF_INSTR(ashr_p16_imm, (vm::opargs::Place16, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitNot_p16, (vm::opargs::Place16, dst))

// 8-bit Bitwise Operations
DEF_INSTR(bitAnd_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(bitAnd_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitOr_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(bitOr_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitXor_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(bitXor_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shl_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(shl_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(shr_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(shr_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(ashr_p8_p8, (vm::opargs::Place8, dst), (vm::opargs::Place8, src))
DEF_INSTR(ashr_p8_imm, (vm::opargs::Place8, dst), (vm::opargs::Immediate, src))
DEF_INSTR(bitNot_p8, (vm::opargs::Place8, dst))
// ========= LOGICAL OPERATIONS ========

// --- 64-bit Integer Comparisons ---
DEF_INSTR(cmpEq_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(cmpEq_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpNeq_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(cmpNeq_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGt_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(cmpGt_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGe_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(cmpGe_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGt_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(ucmpGt_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGe_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(ucmpGe_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLt_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(cmpLt_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLe_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(cmpLe_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLt_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(ucmpLt_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLe_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(ucmpLe_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))

// --- 32-bit Integer Comparisons ---
DEF_INSTR(cmpEq_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(cmpEq_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpNeq_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(cmpNeq_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGt_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(cmpGt_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGe_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(cmpGe_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGt_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(ucmpGt_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGe_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(ucmpGe_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLt_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(cmpLt_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLe_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(cmpLe_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLt_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(ucmpLt_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLe_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(ucmpLe_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))

// --- 16-bit Integer Comparisons ---
DEF_INSTR(cmpEq_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(cmpEq_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpNeq_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(cmpNeq_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGt_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(cmpGt_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGe_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(cmpGe_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGt_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(ucmpGt_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGe_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(ucmpGe_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLt_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(cmpLt_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLe_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(cmpLe_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLt_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(ucmpLt_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLe_p16_p16, (vm::opargs::Place16, lhs), (vm::opargs::Place16, rhs))
DEF_INSTR(ucmpLe_p16_imm, (vm::opargs::Place16, lhs), (vm::opargs::Immediate, rhs))

// --- 8-bit Integer Comparisons ---
DEF_INSTR(cmpEq_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(cmpEq_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpNeq_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(cmpNeq_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGt_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(cmpGt_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpGe_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(cmpGe_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGt_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(ucmpGt_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpGe_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(ucmpGe_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLt_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(cmpLt_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(cmpLe_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(cmpLe_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLt_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(ucmpLt_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(ucmpLe_p8_p8, (vm::opargs::Place8, lhs), (vm::opargs::Place8, rhs))
DEF_INSTR(ucmpLe_p8_imm, (vm::opargs::Place8, lhs), (vm::opargs::Immediate, rhs))

// --- 64-bit Floating Point Comparisons ---
DEF_INSTR(fcmpEq_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(fcmpEq_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpNeq_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(fcmpNeq_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpGt_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(fcmpGt_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpGe_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(fcmpGe_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpLt_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(fcmpLt_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpLe_p64_p64, (vm::opargs::Place64, lhs), (vm::opargs::Place64, rhs))
DEF_INSTR(fcmpLe_p64_imm, (vm::opargs::Place64, lhs), (vm::opargs::Immediate, rhs))

// --- 32-bit Floating Point Comparisons ---
DEF_INSTR(fcmpEq_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(fcmpEq_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpNeq_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(fcmpNeq_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpGt_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(fcmpGt_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpGe_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(fcmpGe_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpLt_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(fcmpLt_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))
DEF_INSTR(fcmpLe_p32_p32, (vm::opargs::Place32, lhs), (vm::opargs::Place32, rhs))
DEF_INSTR(fcmpLe_p32_imm, (vm::opargs::Place32, lhs), (vm::opargs::Immediate, rhs))

// sets the flag if pointer is null
DEF_INSTR(cmpNull_pptr, (vm::opargs::PlacePtr, ptr))

/// Pointer equality: `cmpEq` sets the flag if both pointers point into the same block at the same
/// offset (or are both null), `cmpNeq` if they do not. Pointers have no order.
DEF_INSTR(cmpEq_pptr_pptr, (vm::opargs::PlacePtr, lhs), (vm::opargs::PlacePtr, rhs))
DEF_INSTR(cmpNeq_pptr_pptr, (vm::opargs::PlacePtr, lhs), (vm::opargs::PlacePtr, rhs))

// ========= VARIANT OPERATIONS ========


// Sets `variant`'s inner type to `inner_type`. It also invalidates pointers to its data.
DEF_INSTR(variantSetInner_pvnt_type, (vm::opargs::PlaceVnt, variant), (vm::opargs::Type, inner_type))
/**
 * @brief Sets `dst_ptr` to point at `variant`'s data. Expects `variant` to has `expected_type`
 * set, and if it's not, `destination` becomes nullptr.
 * @note `expected_type` required to know which type is to be expected. There is no other way to
 * obtain type information in the implementation.
 */
DEF_INSTR(
	variantGetInner_pptr_pvnt_type,
	(vm::opargs::PlacePtr, dst_ptr),
	(vm::opargs::PlaceVnt, variant),
	(vm::opargs::Type, expected_type)
)

/**
 * @brief Sets inner type of variant under `variant_ptr` to `inner_type`. It also invalidates
 * pointers to its data.
 */
DEF_INSTR(
	variantSetInner_pptr_type, (vm::opargs::PlacePtr, variant_ptr), (vm::opargs::Type, inner_type)
)

/**
 * @brief Sets `dst_ptr` to point at data of variant under `variant_ptr`. Expects the variant to
 * have `expected_type` set, and if it's not, `destination` becomes nullptr.
 * @note `expected_type` required to know which type is to be expected. There is no other way to
 * obtain type information in the implementation.
 */
DEF_INSTR(
	variantGetInner_pptr_pptr_type,
	(vm::opargs::PlacePtr, dst_ptr),
	(vm::opargs::PlacePtr, variant_ptr),
	(vm::opargs::Type, expected_type)
)

// ========= LABELS AND JUMPS ========

DEF_INSTR(label, (vm::opargs::Label, label))

DEF_INSTR(jmp_label, (vm::opargs::Label, label))
DEF_INSTR(jmpIf_label, (vm::opargs::Label, label))
DEF_INSTR(jmpIfNot_label, (vm::opargs::Label, label))

// ========= FUNCTION OPERATIONS ========

DEF_INSTR(call_func, (vm::opargs::FunctionName, function))
DEF_INSTR(call_builtinfunc, (vm::opargs::BuiltinFunctionName, function))
DEF_INSTR(call_cfunc, (vm::opargs::ExtCFunctionName, function))
DEF_INSTR(call_ffifunc, (vm::opargs::FFIFunctionName, function))

/// Stores a reference to `function` in `dst`. The function's signature must match the function
/// type of `dst`.
DEF_INSTR(mov_pfun_func, (vm::opargs::PlaceFunc, dst), (vm::opargs::FunctionName, function))
/// Copies a function value; source and destination must have the identical function type.
DEF_INSTR(mov_pfun_pfun, (vm::opargs::PlaceFunc, dst), (vm::opargs::PlaceFunc, src))
/**
 * @brief Calls the function referenced by `callee`, with the same convention as `call_func`. The
 * parameters and results are those of the function type of `callee`.
 *
 * Panics if `callee` is null or references no function.
 */
DEF_INSTR(call_pfun, (vm::opargs::PlaceFunc, callee))

DEF_INSTR(setThreadCtx_func, (vm::opargs::FunctionName, function))

// return while performing a tail call
DEF_INSTR(retTailcall_func, (vm::opargs::FunctionName, function))
// return
DEF_INSTR(ret)

// ========= STACK OPERATIONS ========

// initialize local variable on local stack with given type
DEF_INSTR(init_pany_type, (vm::opargs::PlaceAny, var), (vm::opargs::Type, type))
// pop variable from local stack
DEF_INSTR(deinit)

// ========= IO OPERATIONS ========

DEF_INSTR(input_p64, (vm::opargs::Place64, dst))
DEF_INSTR(output_p64, (vm::opargs::Place64, src))

DEF_INSTR(input_p32, (vm::opargs::Place32, dst))
DEF_INSTR(output_p32, (vm::opargs::Place32, src))


// ========= CLASS OPERATIONS ========

// initialises vtable pointer
DEF_INSTR(setVTable_pptr_type, (vm::opargs::PlacePtr, object_ptr), (vm::opargs::Type, type))
// deinitialises vtable pointer
DEF_INSTR(resetVTable_pptr, (vm::opargs::PlacePtr, object_ptr))
// casts pointed object to its superclass
DEF_INSTR(upcast_pptr_pptr, (vm::opargs::PlacePtr, dst), (vm::opargs::PlacePtr, src))
// tries to cast pointed object to its subclass
DEF_INSTR(downcast_pptr_pptr, (vm::opargs::PlacePtr, dst), (vm::opargs::PlacePtr, src))
// calls a method of specified name on an a pointer. Performs the dynamic dispatch.
DEF_INSTR(
	virtualCall_pptr_method, (vm::opargs::PlacePtr, object_ptr), (vm::opargs::MethodName, method)
)

// ========= GENERAL POINTER OPERATIONS ========

// allocates given type, stores pointer
DEF_INSTR(alloc_pptr_type, (vm::opargs::PlacePtr, ptr), (vm::opargs::Type, type))
// frees block under pointer
DEF_INSTR(free_pptr, (vm::opargs::PlacePtr, ptr))


// stores variable at pointer
DEF_INSTR(store_pptr_pany, (vm::opargs::PlacePtr, dst_ptr), (vm::opargs::PlaceAny, src))
// dereferences pointer and stores into a variable
DEF_INSTR(load_pany_pptr, (vm::opargs::PlaceAny, dst), (vm::opargs::PlacePtr, src_ptr))

// stores a pointer to a variable of any type
DEF_INSTR(ref_pptr_pany, (vm::opargs::PlacePtr, dst_ptr), (vm::opargs::PlaceAny, src))
// stores a pointer to a variant variable
DEF_INSTR(ref_pptr_pvnt, (vm::opargs::PlacePtr, dst_ptr), (vm::opargs::PlaceVnt, src))

// ========= STRUCTURE OPERATIONS ========

// loads effective address of struct field
DEF_INSTR(
	structLea_pptr_pptr_field,
	(vm::opargs::PlacePtr, dst_ptr),
	(vm::opargs::PlacePtr, src_data_ptr),
	(vm::opargs::Field, field)
)
DEF_INSTR(
	structLoad_pany_pptr_field,
	(vm::opargs::PlaceAny, dst),
	(vm::opargs::PlacePtr, src_data_ptr),
	(vm::opargs::Field, field)
)
DEF_INSTR(
	structStore_pptr_pany_field,
	(vm::opargs::PlacePtr, dst_data_ptr),
	(vm::opargs::PlaceAny, src),
	(vm::opargs::Field, field)
)

// These are the same as above, but for structs referenced directly.

DEF_INSTR(
	structLea_pptr_pste_field,
	(vm::opargs::PlacePtr, dst_ptr),
	(vm::opargs::PlaceStructure, src_data_struct),
	(vm::opargs::Field, field)
)
DEF_INSTR(
	structLoad_pany_pste_field,
	(vm::opargs::PlaceAny, dst),
	(vm::opargs::PlaceStructure, src_data_struct),
	(vm::opargs::Field, field)
)
DEF_INSTR(
	structStore_pste_pany_field,
	(vm::opargs::PlaceStructure, dst_data_struct),
	(vm::opargs::PlaceAny, src),
	(vm::opargs::Field, field)
)

// ========= STATIC ARRAY OPERATIONS ========

DEF_INSTR(
	fixedSizeTableLea_pptr_pptr_p64,
	(vm::opargs::PlacePtr, dst_ptr),
	(vm::opargs::PlacePtr, src_table_ptr),
	(vm::opargs::Place64, index)
)
DEF_INSTR(
	fixedSizeTableLoad_pany_pptr_p64,
	(vm::opargs::PlaceAny, dst),
	(vm::opargs::PlacePtr, src_table_ptr),
	(vm::opargs::Place64, index)
)

DEF_INSTR(
	fixedSizeTableStore_pptr_pany_p64,
	(vm::opargs::PlacePtr, dst_table_ptr),
	(vm::opargs::PlaceAny, src),
	(vm::opargs::Place64, index)
)

// These are the same as above, but for arrays referenced directly.
DEF_INSTR(
	fixedSizeTableLea_pptr_pfst_p64,
	(vm::opargs::PlacePtr, dst_ptr),
	(vm::opargs::PlaceFSTable, src_table),
	(vm::opargs::Place64, index)
)
DEF_INSTR(
	fixedSizeTableLoad_pany_pfst_p64,
	(vm::opargs::PlaceAny, dst),
	(vm::opargs::PlaceFSTable, src_table),
	(vm::opargs::Place64, index)
)

DEF_INSTR(
	fixedSizeTableStore_pfst_pany_p64,
	(vm::opargs::PlaceFSTable, dst_table),
	(vm::opargs::PlaceAny, src),
	(vm::opargs::Place64, index)
)

// ========= DYNAMIC ARRAY OPERATIONS ========

DEF_INSTR(
	dynTableLea_pptr_pptr_p64,
	(vm::opargs::PlacePtr, dst_ptr),
	(vm::opargs::PlacePtr, src_table_ptr),
	(vm::opargs::Place64, index)
)
DEF_INSTR(
	dynTableLoad_pany_pptr_p64,
	(vm::opargs::PlaceAny, dst),
	(vm::opargs::PlacePtr, src_table_ptr),
	(vm::opargs::Place64, index)
)

DEF_INSTR(
	dynTableStore_pptr_pany_p64,
	(vm::opargs::PlacePtr, dst_table_ptr),
	(vm::opargs::PlaceAny, src),
	(vm::opargs::Place64, index)
)

/**
 * @brief Re-allocates dynamic table under `table_ptr` with
 * `new_elem_count` elements. If given nullptr, then it will allocate
 * a new array.
 * `table_type` is type of the dynamic table itself, not the element type.
 * @note It's counter-intuitive, but if a reallocation has happened, this
 *  instruction will not modify pointer data (unlike in C).
 */
DEF_INSTR(
	dynTableReAlloc_pptr_type_p64,
	(vm::opargs::PlacePtr, dst_table_ptr),
	(vm::opargs::Type, table_type),
	(vm::opargs::Place64, new_elem_count)
)

/**
 * @brief Outputs a dynamic table of bytes as a string.
 */
DEF_INSTR(strOutput_pptr, (vm::opargs::PlacePtr, string_ptr))

// ========= CPOINTER OPERATIONS ========
// Operations on raw C pointers (native addresses obtained via FFI). The native side of these
// copies is unchecked by design - the program is trusted for the native address.

/**
 * @brief Copies `sizeof(pointee)` bytes from the native memory addressed by `src_ptr` into
 * `dst`.
 */
DEF_INSTR(load_pany_pcptr, (vm::opargs::PlaceAny, dst), (vm::opargs::PlaceCPtr, src_ptr))

/**
 * @brief Copies `sizeof(pointee)` bytes from `src` to the native memory addressed by
 * `dst_ptr`.
 */
DEF_INSTR(store_pcptr_pany, (vm::opargs::PlaceCPtr, dst_ptr), (vm::opargs::PlaceAny, src))

/**
 * @brief Copies `sizeof(dst_ptr's pointee)` bytes from the native memory addressed by
 * `src_ptr` to the VM memory pointed to by `dst_ptr`.
 */
DEF_INSTR(read_pptr_pcptr, (vm::opargs::PlacePtr, dst_ptr), (vm::opargs::PlaceCPtr, src_ptr))

/**
 * @brief Copies `sizeof(src_ptr's pointee)` raw bytes from the VM memory pointed to by
 * `src_ptr` to the native memory addressed by `dst_ptr`.
 */
DEF_INSTR(write_pcptr_pptr, (vm::opargs::PlaceCPtr, dst_ptr), (vm::opargs::PlacePtr, src_ptr))


/// Copies a C pointer value; source and destination must have the identical cpointer type
DEF_INSTR(mov_pcptr_pcptr, (vm::opargs::PlaceCPtr, dst), (vm::opargs::PlaceCPtr, src))

/// Reinterprets any cpointer type to any other cpointer type (the analogue of a C cast).
DEF_INSTR(cast_pcptr_pcptr, (vm::opargs::PlaceCPtr, dst), (vm::opargs::PlaceCPtr, src))

DEF_INSTR(cast_pcptr_pptr, (vm::opargs::PlaceCPtr, dst), (vm::opargs::PlacePtr, src_ptr))

/// Writes the native address held by a C pointer of any cpointer type into the 64-bit integer
/// `dst`, which must be an `i64` (the analogue of a C pointer-to-integer cast).
DEF_INSTR(cast_p64_pcptr, (vm::opargs::Place64, dst), (vm::opargs::PlaceCPtr, src))

/// Sets the flag if the C pointer is null (the native address 0). Works with any cpointer type.
DEF_INSTR(cmpNull_pcptr, (vm::opargs::PlaceCPtr, ptr))

/// C pointer equality: `cmpEq` sets the flag if both native addresses are equal, `cmpNeq` if they
/// differ. Works with any two cpointer types. C pointers have no order.
DEF_INSTR(cmpEq_pcptr_pcptr, (vm::opargs::PlaceCPtr, lhs), (vm::opargs::PlaceCPtr, rhs))
DEF_INSTR(cmpNeq_pcptr_pcptr, (vm::opargs::PlaceCPtr, lhs), (vm::opargs::PlaceCPtr, rhs))

/// Performs `dst += offset`, where `offset` is in **bytes** (not pointee elements, unlike C pointer
/// arithmetic).`
DEF_INSTR(add_pcptr_p64, (vm::opargs::PlaceCPtr, dst), (vm::opargs::Place64, offset))

/// Performs `dst += offset`, where `offset` is in **bytes** (not pointee elements, unlike C pointer
/// arithmetic).`
DEF_INSTR(add_pcptr_imm, (vm::opargs::PlaceCPtr, dst), (vm::opargs::Immediate, offset))

// ========= POINTER DECOMPOSITION ========

/**
 * @brief Decomposes a pointer into the id of the block it points into and the byte offset
 * within that block. Throws on a null pointer, which points into no block.
 * @note The id is the identity used by the memory diagnostics, not a native address. It is
 * reproducible across runs of the same program.
 */
DEF_INSTR(
	ptrParts_p64_p64_pptr,
	(vm::opargs::Place64, dst_id),
	(vm::opargs::Place64, dst_offset),
	(vm::opargs::PlacePtr, src_ptr)
)

// ========= TYPE OPERATIONS ========
// Casts a primitive type in-place. This does nothing at runtime, but is needed
// for type checking.
DEF_INSTR(cast_p8_type, (vm::opargs::Place8, value), (vm::opargs::Type, target_type))
DEF_INSTR(cast_p16_type, (vm::opargs::Place16, value), (vm::opargs::Type, target_type))
DEF_INSTR(cast_p32_type, (vm::opargs::Place32, value), (vm::opargs::Type, target_type))
DEF_INSTR(cast_p64_type, (vm::opargs::Place64, value), (vm::opargs::Type, target_type))

// Copies a pointer to a fixed-size table into a pointer to a dynamic table with the same
// element type. The pointer value is unchanged; this is a type-system-only reinterpretation.
// @note The resulting pointer must not be passed to dynTableReAlloc.
DEF_INSTR(
	fstToDynTable_pptr_pptr,
	(vm::opargs::PlacePtr, dst_table_ptr),
	(vm::opargs::PlacePtr, src_table_ptr)
)

// ========= CONVERSION OPERATIONS ========

// Sign Extension
DEF_INSTR(sext_p16_p8, (vm::opargs::Place16, dst), (vm::opargs::Place8, src))
DEF_INSTR(sext_p32_p8, (vm::opargs::Place32, dst), (vm::opargs::Place8, src))
DEF_INSTR(sext_p64_p8, (vm::opargs::Place64, dst), (vm::opargs::Place8, src))
DEF_INSTR(sext_p32_p16, (vm::opargs::Place32, dst), (vm::opargs::Place16, src))
DEF_INSTR(sext_p64_p16, (vm::opargs::Place64, dst), (vm::opargs::Place16, src))
DEF_INSTR(sext_p64_p32, (vm::opargs::Place64, dst), (vm::opargs::Place32, src))

// Zero Extension
DEF_INSTR(zext_p16_p8, (vm::opargs::Place16, dst), (vm::opargs::Place8, src))
DEF_INSTR(zext_p32_p8, (vm::opargs::Place32, dst), (vm::opargs::Place8, src))
DEF_INSTR(zext_p64_p8, (vm::opargs::Place64, dst), (vm::opargs::Place8, src))
DEF_INSTR(zext_p32_p16, (vm::opargs::Place32, dst), (vm::opargs::Place16, src))
DEF_INSTR(zext_p64_p16, (vm::opargs::Place64, dst), (vm::opargs::Place16, src))
DEF_INSTR(zext_p64_p32, (vm::opargs::Place64, dst), (vm::opargs::Place32, src))

// Truncation
DEF_INSTR(trunc_p8_p16, (vm::opargs::Place8, dst), (vm::opargs::Place16, src))
DEF_INSTR(trunc_p8_p32, (vm::opargs::Place8, dst), (vm::opargs::Place32, src))
DEF_INSTR(trunc_p8_p64, (vm::opargs::Place8, dst), (vm::opargs::Place64, src))
DEF_INSTR(trunc_p16_p32, (vm::opargs::Place16, dst), (vm::opargs::Place32, src))
DEF_INSTR(trunc_p16_p64, (vm::opargs::Place16, dst), (vm::opargs::Place64, src))
DEF_INSTR(trunc_p32_p64, (vm::opargs::Place32, dst), (vm::opargs::Place64, src))

// Int to Float
DEF_INSTR(sitofp_p32_p8, (vm::opargs::Place32, dst), (vm::opargs::Place8, src))
DEF_INSTR(sitofp_p64_p8, (vm::opargs::Place64, dst), (vm::opargs::Place8, src))
DEF_INSTR(uitofp_p32_p8, (vm::opargs::Place32, dst), (vm::opargs::Place8, src))
DEF_INSTR(uitofp_p64_p8, (vm::opargs::Place64, dst), (vm::opargs::Place8, src))

DEF_INSTR(sitofp_p32_p16, (vm::opargs::Place32, dst), (vm::opargs::Place16, src))
DEF_INSTR(sitofp_p64_p16, (vm::opargs::Place64, dst), (vm::opargs::Place16, src))
DEF_INSTR(uitofp_p32_p16, (vm::opargs::Place32, dst), (vm::opargs::Place16, src))
DEF_INSTR(uitofp_p64_p16, (vm::opargs::Place64, dst), (vm::opargs::Place16, src))

DEF_INSTR(sitofp_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(sitofp_p64_p32, (vm::opargs::Place64, dst), (vm::opargs::Place32, src))
DEF_INSTR(uitofp_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(uitofp_p64_p32, (vm::opargs::Place64, dst), (vm::opargs::Place32, src))

DEF_INSTR(sitofp_p32_p64, (vm::opargs::Place32, dst), (vm::opargs::Place64, src))
DEF_INSTR(sitofp_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(uitofp_p32_p64, (vm::opargs::Place32, dst), (vm::opargs::Place64, src))
DEF_INSTR(uitofp_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))

// Float to Int
DEF_INSTR(fptosi_p8_p32, (vm::opargs::Place8, dst), (vm::opargs::Place32, src))
DEF_INSTR(fptoui_p8_p32, (vm::opargs::Place8, dst), (vm::opargs::Place32, src))
DEF_INSTR(fptosi_p16_p32, (vm::opargs::Place16, dst), (vm::opargs::Place32, src))
DEF_INSTR(fptoui_p16_p32, (vm::opargs::Place16, dst), (vm::opargs::Place32, src))
DEF_INSTR(fptosi_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(fptoui_p32_p32, (vm::opargs::Place32, dst), (vm::opargs::Place32, src))
DEF_INSTR(fptosi_p64_p32, (vm::opargs::Place64, dst), (vm::opargs::Place32, src))
DEF_INSTR(fptoui_p64_p32, (vm::opargs::Place64, dst), (vm::opargs::Place32, src))

DEF_INSTR(fptosi_p8_p64, (vm::opargs::Place8, dst), (vm::opargs::Place64, src))
DEF_INSTR(fptoui_p8_p64, (vm::opargs::Place8, dst), (vm::opargs::Place64, src))
DEF_INSTR(fptosi_p16_p64, (vm::opargs::Place16, dst), (vm::opargs::Place64, src))
DEF_INSTR(fptoui_p16_p64, (vm::opargs::Place16, dst), (vm::opargs::Place64, src))
DEF_INSTR(fptosi_p32_p64, (vm::opargs::Place32, dst), (vm::opargs::Place64, src))
DEF_INSTR(fptoui_p32_p64, (vm::opargs::Place32, dst), (vm::opargs::Place64, src))
DEF_INSTR(fptosi_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))
DEF_INSTR(fptoui_p64_p64, (vm::opargs::Place64, dst), (vm::opargs::Place64, src))

// Float to float
DEF_INSTR(fptrunc_p32_p64, (vm::opargs::Place32, dst), (vm::opargs::Place64, src))
DEF_INSTR(fpext_p64_p32, (vm::opargs::Place64, dst), (vm::opargs::Place32, src))

// ========= MISC ========


DEF_INSTR(nop)

// terminates execution
DEF_INSTR(exit)

/**
 * @brief This is a very internal instruction, that should not be used in regular bytecode.
 * Initializes a new local variable with a copy of the data held by a VMValue of the same process.
 * @arg0 - the initialized local variable.
 * @arg1 - type of the local variable.
 * @arg2 - address of the source `vm::IVMValue`.
 * @TODO: #3750 The address is only valid, because the process owning the `vm::IVMValue` outlives
 * every use of the bytecode. Replace the raw address once CTV is VMValue based.
 */
DEF_INSTR(
	initFromVMValue_pany_type_imm,
	(vm::opargs::PlaceAny, var),
	(vm::opargs::Type, type),
	(vm::opargs::Immediate, vm_value)
)

#ifdef DEFAULT_HANDLE_INSTR
	#undef DEFAULT_HANDLE_INSTR
	#undef HANDLE_INSTR
#endif

#ifdef DEFAULT_HANDLE_INSTR_ARGS
	#undef DEFAULT_HANDLE_INSTR_ARGS
	#undef HANDLE_INSTR_ARGS
#endif

#ifdef DEFAULT_DEF_INSTR
	#undef DEFAULT_DEF_INSTR
	#undef DEF_INSTR
#endif
