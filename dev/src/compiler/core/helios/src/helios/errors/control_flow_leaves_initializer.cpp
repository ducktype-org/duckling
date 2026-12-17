// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "control_flow_leaves_initializer.hpp"

#include <helios/utils/hout_walkers.hpp>

#include <base/collections/optional.hpp>

#include <diagnostic/core/diagnostic_arguments.hpp>
#include <query_framework/query_errors.hpp>

namespace compiler::helios {

	ControlFlowLeavesInitializerError::ControlFlowLeavesInitializerError(
		dia::StablePosition source_position, std::string keyword, std::string place
	):
		  MessageWithCodeFragmentAndCause(source_position) {
		addArgument<dia::TextArgument>("keyword", std::move(keyword));
		addArgument<dia::TextArgument>("place", std::move(place));
	}

	void refuseControlFlowLeavingInitializer(
		query::Context& ctx, const code::Expr& expr, std::string_view place
	) {
		if_opt_some(code::findControlFlowLeavingExpr(expr), leaving) {
			const auto position = leaving.stmt->getPosition().value();
			ctx.log<ControlFlowLeavesInitializerError>(
				position, std::string(leaving.keyword), std::string(place)
			);
			query::throwFailed();
		}
	}
}
