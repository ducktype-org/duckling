// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "default_argument_uses_parameter.hpp"

#include <helios/symbols/symbol_id.hpp>
#include <helios/utils/hout_walkers.hpp>

#include <base/collections/optional.hpp>

#include <diagnostic/core/diagnostic_arguments.hpp>
#include <query_framework/query_errors.hpp>

namespace compiler::helios {

	DefaultArgumentUsesParameterError::DefaultArgumentUsesParameterError(
		dia::StablePosition source_position, std::string param
	):
		  MessageWithCodeFragmentAndCause(source_position) {
		addArgument<dia::TextArgument>("parameter", std::move(param));
	}

	void refuseParameterInDefaultArgument(
		query::Context&           ctx,
		const code::Expr&         expr,
		const std::vector<SymID>& parameters,
		dia::StablePosition       fallback_position
	) {
		if_opt_some(code::findParameterUseInExpr(expr, parameters), use) {
			const auto use_position = use->getPosition();
			ctx.log<DefaultArgumentUsesParameterError>(
				use_position.has_value() ? use_position.value() : fallback_position,
				name(use->symbol).str()
			);
			query::throwFailed();
		}
	}
}
