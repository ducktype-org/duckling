// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "mir_unit.hpp"

#include "mir_queries.hpp"

#include <base/extend_cpp/variant_match.hpp>

namespace compiler::mir {
	query::QResult<MIRUnit> lowerToMIRUnit(query::Context& ctx, CRef<helios::HOUTUnit> hout_unit) {
		MIRUnit unit_result;
		bool    is_failed = false;

		// Functions:
		for (const auto& hout_function: hout_unit->functions) {
			CRef<LowerToMIRFunctionResult> mir_function
			    = ctx.query<mir::LowerToMIRFunction>({ hout_function });

			if (mir_function->hasFailed())
				is_failed = true;
			else
				unit_result.mir_functions.emplace_back(&mir_function->valueOrPanic());
		}

		for (const auto& hout_global: hout_unit->glob_data) {
			// Discard information-less globals.
			// @TODO: #4261 this also discards their initializer, so its side effects never happen.
			if (not hout_global->type.getType().carriesInformation(ctx)) continue;
			auto mir_data_result = ctx.query<LowerGlobalData>({ hout_global });
			if (mir_data_result->hasFailed())
				is_failed = true;
			else
				unit_result.mir_globals.emplace_back(&mir_data_result->valueOrPanic());
		}


		if (is_failed) return query::Failed();

		return unit_result;
	}
}
