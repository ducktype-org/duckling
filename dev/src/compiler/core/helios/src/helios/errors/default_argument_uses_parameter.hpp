// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/hout/elements/expr.hpp>
#include <helios/symbols/symbol_id.hpp>

#include <diagnostic/message.hpp>
#include <diagnostic/stable_position.hpp>
#include <query_framework/context/context.hpp>

#include <string>
#include <vector>

namespace compiler::helios {

	/**
	 * @brief Error reported for a default argument that uses a parameter of its function, like
	 * `b` in `fun f(a: i64, b: i64 = a)`.
	 */
	class DefaultArgumentUsesParameterError final: public dia::MessageWithCodeFragmentAndCause {
		[[nodiscard]] dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "type_check",
			         .name          = "default_argument_uses_parameter" };
		}

	public:
		DefaultArgumentUsesParameterError(dia::StablePosition source_position, std::string param);
	};

	/**
	 * @brief Log `DefaultArgumentUsesParameterError` and fail the query when the default argument
	 * `expr` uses one of `parameters`, the symbols of the function's parameters (the implicit
	 * `self` included).
	 *
	 * A default argument is copied into every call that omits it, where the parameters of the
	 * called function are not defined.
	 *
	 * @param fallback_position reported when the use has no position of its own, e.g. the `self`
	 * of an implicit field access.
	 */
	void refuseParameterInDefaultArgument(
		query::Context&           ctx,
		const code::Expr&         expr,
		const std::vector<SymID>& parameters,
		dia::StablePosition       fallback_position
	);

}
