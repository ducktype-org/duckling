// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "lir_unit.hpp"

#include <lir/lir_lowering/lir_lowering.hpp>
#include <mir/mir_structure/mir_structure.hpp>

#include <base/extend_cpp/variant_match.hpp>

namespace compiler::lir {
	LIRUnit lowerToLIRUnit(query::Context& ctx, const mir::MIRUnit& mir_unit) {
		LIRUnit lir_unit;

		// Functions:
		for (const auto& mir_function: mir_unit.mir_functions) {
			CRef lir_function = ctx.query<lir::LowerToLIRFunction>({ mir_function });
			lir_unit.lir_functions.push_back(lir_function);
		}

		// Globals:
		for (const auto& mir_global: mir_unit.mir_globals) {
			CORE_ASSERT(
				mir_global->global.type.getType().carriesInformation(ctx),
				"Information-less global should have been discarded in MIR lowering"
			);

			auto lir_global = LIRGlobal::fromMIR(ctx, mir_global->global);
			auto metadata   = LIRVariableMetadata::fromHeliosId(ctx, mir_global->global.helios_id);

			variant_match(mir_global->initial_value) {
				variant_case(ctv::CompileTimeValue, ctv_initial_value) {
					// @future #1554 -- const ctors will probably be added here (or in backends), if
					// we decide to add them. See #1554 for more details.

					lir_unit.lir_globals.emplace_back(
						LIRGlobalData{
							.global              = lir_global,
							.data_initialization = ctv_initial_value,
							.metadata            = metadata,
						}
					);
				}
				variant_case(mir::MIRCtorDtorPair, pair) {
					auto lir_ctor_function
					    = ctx.query<lir::LowerToLIRFunction>({ pair.constructor });
					base::Optional<CRef<lir::Function>> lir_dtor_function;
					if_opt_some(pair.destructor, mir_dtor) lir_dtor_function
					    = ctx.query<lir::LowerToLIRFunction>({ mir_dtor });
					lir_unit.lir_globals.emplace_back(LIRGlobalData{
                        .global = lir_global,
                        .data_initialization = LIRGlobalData::CTorDtorPair{
                            .global_ctor = lir_ctor_function,
                            .global_dtor = lir_dtor_function,
                        },
                        .metadata = metadata,
                    });
				}
				variant_default {
					CORE_PANIC("Unhandled MIRGlobalData initial value type in lowerToLIRUnit");
				}
			}
		}


		return lir_unit;
	}
}
