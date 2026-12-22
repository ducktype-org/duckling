// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <ctv/ctv.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/value_type.hpp>

#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>

#include <utility>
#include <variant>
#include <vector>

namespace compiler::helios::templates {
	/**
	 * @brief Key for the template argument deduction of a call to a function template.
	 */
	struct TemplateDeductionKey final {
		/**
		 * @brief The function template being called.
		 */
		SymID template_sym_id;

		/**
		 * @brief The types of the positional arguments of the call, in order, without the `self`
		 * of a method.
		 */
		std::vector<tsh::ValueType<>> positional_argument_types;

		/**
		 * @brief The names and types of the named arguments of the call, in order.
		 */
		std::vector<std::pair<base::StrID, tsh::ValueType<>>> named_argument_types;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const;
	};

	/**
	 * @brief Why the template arguments could not be deduced.
	 */
	struct TemplateDeductionFailure final {
		enum class Reason : uint8_t {
			/**
			 * @brief A template parameter is not a type, which deduction does not support yet.
			 */
			NonTypeParameter,

			/**
			 * @brief No argument determines the template parameter.
			 */
			Undeduced,

			/**
			 * @brief The arguments allow more than one value of the template parameter.
			 */
			Ambiguous,

			/**
			 * @brief There are too many ways to match the arguments with the parameters.
			 */
			Overflow,

			/**
			 * @brief The type of a function parameter in the instance baked with the deduced
			 * arguments is not the type the arguments were matched with, e.g. because it depends
			 * on a condition on a template parameter.
			 */
			ParameterTypeChanged,
		};

		Reason reason;

		usize parameter_index;

		base::StrID parameter_name;
	};

	/**
	 * @brief The deduced template arguments, which 1-1 match the template parameters, or the reason
	 * of the failure.
	 */
	using TemplateDeductionResult
	    = std::variant<std::vector<ctv::CompileTimeValue>, TemplateDeductionFailure>;

	/**
	 * @brief Deduces the template arguments of a function template from the argument types of a
	 * call.
	 *
	 * The template is baked with a placeholder type for each type parameter, and the parameter
	 * types of the baked declaration are matched against the argument types, from left to right.
	 * A template parameter is determined by the first argument it is matched with; later arguments
	 * are left to the coercions of the call. The deduction is structural: references, pointers,
	 * slices, arrays, tuples, function types, variants and instances of class templates are peeled
	 * off until a placeholder is reached, like `T` in `ref T` matched with `ref i64`, in
	 * `T | None` matched with `i64 | None`, or in `Pair[T, i64]` matched with `Pair[bool, i64]`.
	 * Below the top level the reference kind is a part of the matched type. Matching collects all
	 * the solutions: a variant tries every assignment of its alternatives, which have to fit
	 * exactly, and the solutions of the arguments are joined, keeping the earlier values when an
	 * argument agrees with none of them. The deduction fails unless exactly one solution
	 * determines all the parameters. The template is then baked with the deduced arguments, and
	 * the deduction fails if a parameter type of the instance differs from its type with
	 * placeholders where the deduced arguments are put in place of the placeholders.
	 *
	 * @pre The template is a function template (see isFunctionTemplate).
	 * @return The deduced arguments, ready to bake the template, or the reason why they could not
	 * be deduced. Fails only if the template declaration or its instance fails to compile.
	 */
	DECLARE_QUERY(
		QueryTemplateArgumentDeduction,
		TemplateDeductionKey,
		CRef<query::QResult<TemplateDeductionResult>>,
		({})
	);
}
