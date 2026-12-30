// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file template_deduction_internal.hpp
 * @brief The internals of the template argument deduction, exposed only for testing. The
 * compiler uses QueryTemplateArgumentDeduction from template_deduction.hpp.
 */

#pragma once

#include "template_deduction.hpp"

#include <ctv/ctv.hpp>
#include <helios/tsh/value_type.hpp>

#include <utility>
#include <variant>
#include <vector>

namespace compiler::helios::templates {
	/**
	 * @brief A parameter of a function template baked with placeholders.
	 */
	struct ParameterPattern final {
		base::StrID      name;
		tsh::ValueType<> type;
	};

	/**
	 * @brief The deduction did not find exactly one value for every template parameter.
	 */
	struct NotDetermined final {
		TemplateDeductionFailure::Reason reason;

		/**
		 * @brief The first template parameter without a single deduced value.
		 */
		usize parameter_index;
	};

	/**
	 * @brief Matches the parameter types of a function template baked with placeholders against
	 * the argument types of a call, as described in QueryTemplateArgumentDeduction.
	 * @note Exposed only for testing, the compiler uses QueryTemplateArgumentDeduction.
	 * @param template_parameter_count The number of template parameters, which the placeholders
	 * in @p patterns index.
	 * @return The deduced template arguments, or which template parameter was not determined and
	 * why.
	 */
	std::variant<std::vector<ctv::CompileTimeValue>, NotDetermined> deduceTemplateArguments(
		usize                                                        template_parameter_count,
		const std::vector<ParameterPattern>&                         patterns,
		const std::vector<tsh::ValueType<>>&                         positional_argument_types,
		const std::vector<std::pair<base::StrID, tsh::ValueType<>>>& named_argument_types
	);
}
