// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <frontend/pst_parser/elements/common/elements_list.hpp>
#include <helios/hout/elements/expr.hpp>
#include <helios/hout/hout.hpp>

#include <base/pointers/box.hpp>

#include <query_framework/query_result.hpp>

namespace compiler::helios::code {
	/**
	 * @brief The call made by @p processFunctionCall.
	 */
	struct ProcessedCall final {
		Box<Expr> call;

		/**
		 * The receiver, when the called function does not take `self`. It is not a part of @ref
		 * call, so it still has to be evaluated by the caller.
		 */
		base::Optional<Box<Expr>> unused_receiver;
	};

	/**
	 * @brief Determines the correct function to call (i.e. performs the overload resolution) from
	 * the given call expression and creates CallExpr from it. The function is selected based on
	 * argument types and named arguments, but not the name, so all provided candidates must have
	 * the expected name. If no function or multiple functions match the call, an error is returned.
	 *
	 * @note takes actual symbols that might be called, does not perform any lookup.
	 *
	 * @param candidates Contains all candidate functions that could be called. With a @p receiver
	 * they may mix methods and functions that do not take `self`, like static methods.
	 * @param callee_element The PST element representing the identifier of the function being
	 * called, like `foo` in `foo(10)` or `object.foo(10)`.
	 * @param call_expr The PST call expression representing the function call. (the `(...)` part
	 * and not the callee)
	 * @param receiver The processed value the call is made on, like `object` in `object.foo(10)`,
	 * with its original value category. It is the first argument of the methods only, implicitly
	 * taken by `ref` when the selected overload expects a `ref`.
	 */
	query::QResult<ProcessedCall> processFunctionCall(
		query::Context&               ctx,
		const std::vector<SymID>&     candidates,
		pst::Access<pst::LangElement> callee_element,
		pst::Access<pst::expr::Call>  call_expr,
		base::Optional<Box<Expr>>     receiver = {}
	);

	/**
	 * @brief Creates a call through @p callee, a value of a function type, like `f(1, 2)` where `f`
	 * is a variable. Only positional arguments are allowed, each is coerced to the corresponding
	 * parameter type of the function type. Logs an error if @p callee is not of a function type.
	 *
	 * @param callee The expression producing the called value.
	 * @param whole_call_origin The origin of the whole call expression.
	 * @param call_expr The PST call expression (the `(...)` part).
	 */
	query::QResult<Box<Expr>> processIndirectCall(
		query::Context&              ctx,
		Box<Expr>                    callee,
		ElementOrigin                whole_call_origin,
		pst::Access<pst::expr::Call> call_expr
	);

	/**
	 * @brief Looks up the bracket operator methods named @p name (`()` or `[]`) in the type of
	 * @p self_arg. Only classes declare bracket operators, so for other types the result is empty.
	 *
	 * Logs an error if the operators exist, but none of them is visible from the call.
	 *
	 * @param self_arg The value the brackets are applied to, like `object` in `object[10]`.
	 * @param call_expr The PST call expression, whose scope decides the visibility of the
	 * operators.
	 */
	query::QResult<std::vector<SymID>> findBracketOperatorCandidates(
		query::Context&              ctx,
		CRef<Expr>                   self_arg,
		base::StrID                  name,
		pst::Access<pst::expr::Call> call_expr
	);

	/**
	 * @brief Same as @p processFunctionCall, but for a bracket operator method, like
	 * `object(10)` or `object[10]`. The brackets themselves are the callee, and @p self_arg is the
	 * value they are applied to.
	 *
	 * @param candidates The bracket operator methods, see @p findBracketOperatorCandidates.
	 * @param call_expr The PST call expression, whose arguments are the arguments of the operator.
	 * @param self_arg The processed value the brackets are applied to.
	 */
	query::QResult<Box<Expr>> processBracketOperatorCall(
		query::Context&              ctx,
		const std::vector<SymID>&    candidates,
		pst::Access<pst::expr::Call> call_expr,
		Box<Expr>                    self_arg
	);

	/**
	 * @brief Determines the correct function to call (i.e. performs the overload resolution) from
	 * the given argument expressions and creates a callexpr from it. The function is selected based
	 * on argument types only, not the name, so all provided candidates must have the expected name.
	 * If no function or multiple functions match the call, an error is returned.
	 *
	 * @note takes actual symbols that might be called, does not perform any lookup.
	 *
	 * @param candidates Contains all candidate functions that could be called. The left-hand side
	 * is the `self` argument of the methods and may be implicitly taken by `ref`.
	 * @param lhs The preprocessed left-hand side argument of the operator call.
	 * @param rhs The preprocessed right-hand side argument of the operator call.
	 * @param op_origin Operator origin used for callee origin.
	 */
	query::QResult<Box<Expr>> processBinaryOperatorCall(
		query::Context&           ctx,
		const std::vector<SymID>& candidates,
		Box<Expr>                 lhs,
		Box<Expr>                 rhs,
		ElementOrigin             op_origin
	);

	/**
	 * @brief Determines the correct function to call (i.e. performs the overload resolution) from
	 * the given argument expression and creates a callexpr from it. The function is selected based
	 * on the argument type only, not the name, so all provided candidates must have the expected
	 * name. If no function or multiple functions match the call, an error is returned.
	 *
	 * @note takes actual symbols that might be called, does not perform any lookup.
	 *
	 * @param candidates Contains all candidate functions that could be called. The operand is the
	 * `self` argument of the methods and may be implicitly taken by `ref`.
	 * @param inner The preprocessed argument of the operator call.
	 * @param op_origin Operator origin used for callee origin.
	 * @param operatoriness Whether we're dealing with a prefix or suffix operator.
	 */
	query::QResult<Box<Expr>> processUnaryOperatorCall(
		query::Context&                        ctx,
		const std::vector<SymID>&              candidates,
		Box<Expr>                              inner,
		ElementOrigin                          op_origin,
		HOUTFunctionDeclaration::Operatoriness operatoriness
	);

	/**
	 * @brief The HELIOS arguments of the call, both positional and named,
	 * used for the later processing by `callOverloadResolution` function.
	 */
	struct CallArguments {
		std::vector<Box<Expr>>                          positional_arguments;
		std::vector<std::tuple<base::StrID, Box<Expr>>> named_arguments;

		/// Which candidates get the first positional argument as `self`.
		enum class Receiver {
			/// None, it is an ordinary argument, or there are no arguments.
			None,
			/// The methods, and the other candidates are called without it, like the `object` of
			/// `object.method(arg1)`.
			OnlyForMethods,
			/// The methods, and it is an ordinary argument of the other candidates, like an operand
			/// of an operator.
			ForEveryCandidate,
		};
		Receiver receiver = Receiver::None;
	};

	/**
	 * @brief The PST origins of the call, used for constructing the proper origin of the CallExpr
	 * and for error reporting. Used only by the `callOverloadResolution` function.
	 */
	struct CallPstOrigin {
		/// The PST origin of the whole call for example `namespace.object.method(arg1, arg2)`
		ElementOrigin whole_call_origin;
		// The `identifier` part of the call, for example only the `method` part of the previous example
		ElementOrigin callee_origin;
		// note. fields above could be a PST only structure in the future, since the ElementOrigin
		// can be also generated, we loose some information and have to assume that there are PST
		// elements inside.

		/// The ElementOrigin of each argument, not that some arguments may be generated like `self`
		/// argument.
		std::vector<ElementOrigin>
			arguments_origin;  // whole arguments, with the name if it is a named argument, for
			                   // example `arg1`, `arg2` or `name: arg3`
	};
}
