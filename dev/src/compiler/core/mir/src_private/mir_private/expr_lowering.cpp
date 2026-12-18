// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "expr_lowering.hpp"

#include <helios/hout/elements/expr.hpp>
#include <helios/hout/visitors.hpp>
#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/utils/get_expr_symid.hpp>
#include <mir/mir_lowering/mir_liveness.hpp>
#include <mir/mir_structure/mir_structure.hpp>
#include <mir_private/stmt_lowering.hpp>
#include <mir_private/utils/bounds_check.hpp>

#include <base/config/build_type.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>

#include <diagnostic/placeholder.hpp>
#include <query_framework/standard_query/query_impl.hpp>

#include <algorithm>
#include <concepts>
#include <ranges>

namespace compiler::mir {

	/**
	 * @brief A resolved MIR operation together with the `extra_params` it needs.
	 * Used by the builtin-operator lowering helpers, since meta operations lower to a single
	 * `Operation::MetaTypeOperation` parametrized by `MetaParameters`.
	 */
	class OperationWithParams final {
	public:
		Operation       operation;
		InstrParameters params = NoInstrParameters{};

		OperationWithParams(Operation op, InstrParameters param = NoInstrParameters{}):
			  operation(op),
			  params(param) {}
	};

	/**
	 * @brief Visitor that implements actual logic of lowering expression.
	 * @note The result of the visitor is stored in out member. To store expr
	 * result somewhere, call finalize with place to store it
	 */
	struct ExprBlockVisitor final: public hc::HoutExprVisitor {
		BlockBuilderRef continuation;

		base::Optional<ExprLowerRes> out;

		FunctionBuilder& function;

		/**
		 * The scope of the expression, where it and its result should live in.
		 */
		ScopeRef expr_scope;

		const ControlFlowTargets& targets;

		ExprBlockVisitor(
			BlockBuilderRef           continuation,
			FunctionBuilder&          function,
			ScopeRef                  expr_scope,
			const ControlFlowTargets& targets
		):
			  continuation(continuation),
			  function(function),
			  expr_scope(expr_scope),
			  targets(targets) {}

		void output(ExprLowerRes&& lowering_result) {
			CORE_ASSERT(out.empty(), "Output already set.");
			out.emplace(std::move(lowering_result));
		}

		void valueOutput(BlockBuilderRef begin, const MIRValue& value) {
			CORE_ASSERT(out.empty(), "Output already set.");
			out.emplace(ExprLowerRes(begin, value));
		}

		void noValueOutput(
			BlockBuilderRef                      begin,
			const BlockBuilder::InstructionHole& hole,
			const Instruction&                   instr,
			const tsh::ValueType<>&              type
		) {
			CORE_ASSERT(out.empty(), "Output already set.");
			CORE_ASSERT(instr.output.empty(), "instruction shouldn't have output set.");
			out.emplace(ExprLowerRes(begin, ExprLowerRes::Finalizer(hole, instr, type)));
		}

		/**
		 * @brief valueOutput() for a value a `move` hands the ownership of over.
		 *
		 * The value is read from source and source_local stops owning it. Only the consumer
		 * knows which instruction the `Move` flag belongs on, so the `Assign` built here is just
		 * the fallback for a consumer that does not take the value over.
		 */
		void movedValueOutput(
			BlockBuilderRef                      begin,
			const BlockBuilder::InstructionHole& hole,
			const MIRValue&                      source,
			MIRLocalRef                          source_local,
			const tsh::ValueType<>&              type,
			InstructionMetadata                  metadata
		) {
			CORE_ASSERT(out.empty(), "Output already set.");
			const Instruction owning_assign(
				Operation::Assign, {}, { source }, { flagMove(source_local) }, expr_scope, {}, metadata
			);
			out.emplace(ExprLowerRes(
				begin,
				ExprLowerRes::MovedValue{
					.source        = source,
					.source_local  = source_local,
					.owning_assign = ExprLowerRes::Finalizer(hole, owning_assign, type),
				}
			));
		}

		ExprLowerRes lowerSubExpr(const hc::Expr& expr, BlockBuilderRef continuation) {
			return lowerExpr(expr, continuation, function, expr_scope, targets);
		}

		/**
		 * @brief Lowers a subexpression whose result has to be addressable.
		 *
		 * A result that is not a place (e.g. a constant) is stored in a temporary first.
		 *
		 * @return The block beginning the lowered subexpression and the place holding its result.
		 */
		std::pair<BlockBuilderRef, MIRPlace> lowerSubExprAsPlace(
			const hc::Expr& expr, BlockBuilderRef continuation
		) {
			auto store_hole = continuation->addHole();
			auto lowered    = lowerSubExpr(expr, continuation);
			auto result     = lowered.getResult(function);

			if (const auto* place = std::get_if<MIRPlace>(&result.getVariant())) {
				store_hole.fillNop(expr_scope);
				return { lowered.begin, *place };
			}

			const auto tmp = function.addTmp(expr.expression_type.getValueType(), expr_scope);
			store_hole.fill(
				Instruction{ Operation::Assign,
				             MIRPlace(tmp),
				             { result },
				             { flagConstruct(tmp) },
				             expr_scope,
				             {},
				             { expr.getPosition() } }
			);
			return { lowered.begin, MIRPlace(tmp) };
		}

		void visitLiteralUnitExpr(const hc::LiteralUnitExpr&) override {
			valueOutput(continuation, MIRValue{ MIRConstant{ ctv::CompileTimeValue::UnitCTV() } });
		}

		void visitLiteralNumericExpr(const hc::LiteralNumericExpr& value) override {
			valueOutput(continuation, MIRValue{ MIRConstant{ value.value } });
		}

		void visitLiteralBoolExpr(const hc::LiteralBoolExpr& expr) override {
			valueOutput(continuation, MIRValue{ MIRConstant{ expr.value } });
		}

		void visitLiteralCharExpr(const hc::LiteralCharExpr& expr) override {
			valueOutput(continuation, MIRValue{ MIRConstant{ expr.value } });
		}

		void visitLiteralStringExpr(const hc::LiteralStringExpr& expr) override {
			valueOutput(
				continuation,
				MIRValue{ MIRConstant{ ctv::CompileTimeValue::CharSliceValue{ expr.value } } }
			);
		}

		void visitLiteralTypeExpr(const hc::LiteralTypeExpr& expr) override {
			valueOutput(continuation, MIRValue{ MIRConstant{ expr.value_type } });
		}

		void visitIdentifierExpr(const hc::IdentifierExpr& expr) override {
			if (helios::isFunctionLike(helios::kind(expr.symbol))) {
				valueOutput(continuation, MIRValue{ MIRFunctionLiteral{ expr.symbol } });
				return;
			}
			if (helios::kind(expr.symbol) == helios::SymbolKind::Class) {
				auto class_type = function.getContext().query<tsh::QueryClassType>({ expr.symbol });
				valueOutput(
					continuation, MIRValue{ MIRConstant{ tsh::ValueType<>::direct(class_type) } }
				);
				return;
			}

			auto optional_local = function.findLocal(expr.symbol);

			if (optional_local.has_value()) {
				valueOutput(continuation, MIRValue{ optional_local.value() });
			} else {
				auto& ctx         = function.getContext();
				auto  symbol_kind = helios::kind(expr.symbol);
				CORE_ASSERT(
					symbol_kind == helios::SymbolKind::Variable
				        || symbol_kind == helios::SymbolKind::Const
				        || helios::isStaticField(ctx, expr.symbol),
					"IdentifierExpr symbol should be a local variable, a global variable, a "
					"constant or a static field."
				);

				// A static field is stored the same way a global variable is.
				MIRGlobal::Kind global_kind = (symbol_kind == helios::SymbolKind::Const)
				                                ? MIRGlobal::Kind::Constant
				                                : MIRGlobal::Kind::Variable;

				valueOutput(
					continuation,
					MIRValue{
						MIRGlobal(
							{
								expr.symbol,
								expr.expression_type.getValueType(),
								global_kind,
							}
						),
					}
				);
			}
		}

		void visitReusableExpr(const helios::code::ReusableExpr& expr) override {
			// If this is the subsequent use of the expression,
			// simply return the temporary value assigned to it.
			auto target_location = function.getTmpForReusableExpr(expr, expr_scope);
			if (not expr.first_use) {
				valueOutput(continuation, target_location);
				return;
			}

			// Otherwise, compute the value of the expression.
			auto assign_hole   = continuation->addHole();
			auto lowered_inner = lowerSubExpr(*expr.inner, continuation);
			lowered_inner.storeResultInGivenPlace(
				MIRPlace(target_location),
				assign_hole,
				{ flagConstruct(target_location) },
				expr_scope,
				{}
			);

			valueOutput(lowered_inner.begin, target_location);
		}

		// @TODO: #1333 The result is always materialized in a temporary, even when the expression
		// only feeds a branch (`if a and b`). A jumping visitor would lower the operands straight
		// into the terminators of the enclosing control flow instead.
		void doLazyBinaryEvaluation(const hc::BinaryOperatorExpr& expr) {
			CORE_ASSERT(
				expr.operation == hc::BuiltinBinary::BooleanOr
			        or expr.operation == hc::BuiltinBinary::BooleanAnd,
				"Invalid call."
			);
			bool        is_and       = expr.operation == hc::BuiltinBinary::BooleanAnd;
			std::string debug_prefix = is_and ? "and" : "or";

			auto boolean_type = expr.expression_type.getValueType();
			CORE_ASSERT(
				boolean_type.getType().getKind() == tsh::Kind::Bool,
				"Lazily evaluated binary operators are boolean."
			);
			const auto result = function.addTmp(boolean_type, expr_scope);

			auto rhs_block = function.newBlock(debug_prefix + ".rhs");
			rhs_block->setTerminator(
				{ Operation::Jump, {}, { continuation->getID() }, {}, expr_scope }
			);
			auto rhs_store_result_hole = rhs_block->addHole();
			auto lowered_right         = lowerSubExpr(*expr.rhs, rhs_block);
			lowered_right.storeResultInGivenPlace(
				MIRPlace(result),
				rhs_store_result_hole,
				{ flagReinit(result) },
				expr_scope,
				{ expr.getPosition() }
			);

			auto lhs_block     = function.newBlock(debug_prefix + ".lhs");
			auto rhs_entry     = lowered_right.begin->getID();
			auto if_true_cont  = is_and ? rhs_entry : continuation->getID();
			auto if_false_cont = is_and ? continuation->getID() : rhs_entry;
			lhs_block->setTerminator(
				{
					Operation::Branch,
					{},
					{ MIRPlace(result), if_true_cont, if_false_cont },
					{},
					expr_scope,
				}
			);

			auto lhs_store_result_hole = lhs_block->addHole();
			auto lowered_left          = lowerSubExpr(*expr.lhs, lhs_block);
			lowered_left.storeResultInGivenPlace(
				MIRPlace(result),
				lhs_store_result_hole,
				{ flagConstruct(result) },
				expr_scope,
				{ expr.getPosition() }
			);

			valueOutput(lowered_left.begin, result);
		}

		void visitBinaryOperatorExpr(const hc::BinaryOperatorExpr& expr) override {
			IF_BUILD_TYPE_DEV({
				const bool lhs_trivial
				    = expr.lhs->expression_type.getValueType().isTriviallyDestructible(
						function.getContext()
					);
				const bool rhs_trivial
				    = expr.rhs->expression_type.getValueType().isTriviallyDestructible(
						function.getContext()
					);

				CORE_ASSERT(
					lhs_trivial and rhs_trivial,
					"Operand of a builtin operator have to be trivially destructible, to opt out "
					"an unneeded temporary. If this ever stops holding just change "
					"`getResultAndTakeOwnership()` to `getResult()`"
				);
			})

			if (expr.operation == hc::BuiltinBinary::BooleanOr
			    or expr.operation == hc::BuiltinBinary::BooleanAnd)
				return doLazyBinaryEvaluation(expr);


			// Construct the result of the expression in reverse.
			auto target_construction_hole = continuation->addHole();

			std::vector<OperationFlag> flags;

			auto       lowered_right = lowerSubExpr(*expr.rhs, continuation);
			const auto res_right     = lowered_right.getResultAndTakeOwnership(function, flags);
			auto       lowered_left  = lowerSubExpr(*expr.lhs, lowered_right.begin);
			const auto res_left      = lowered_left.getResultAndTakeOwnership(function, flags);

			// Fill the hole with the binary operation.
			const auto result_type           = expr.expression_type.getValueType();
			const auto operation_with_params = builtinBinaryToOperation(expr.operation);

			noValueOutput(
				lowered_left.begin,
				target_construction_hole,
				Instruction(
					operation_with_params.operation,
					{},
					{ res_left, res_right },
					flags,
					expr_scope,
					operation_with_params.params,
					{ expr.getPosition() }
				),
				result_type
			);
		}

		void visitUnaryOperatorExpr(const hc::UnaryOperatorExpr& expr) override {
			CORE_ASSERT(
				expr.expr->expression_type.getValueType().isTriviallyDestructible(
					function.getContext()
				),
				"Operand of a builtin operator have to be trivially destructible, to opt out "
				"an unneeded temporary. If this ever stops holding just change "
				"`getResultAndTakeOwnership()` to `getResult()`"
			);

			// Construct the result of the expression in reverse.
			auto target_construction_hole = continuation->addHole();

			std::vector<OperationFlag> flags;

			auto       lowered     = lowerSubExpr(*expr.expr, continuation);
			const auto res_lowered = lowered.getResultAndTakeOwnership(function, flags);

			const auto result_type = expr.expression_type.getValueType();

			const auto [operation, param] = builtinUnaryToOperation(expr.operation);

			noValueOutput(
				lowered.begin,
				target_construction_hole,
				Instruction(
					operation, {}, { res_lowered }, flags, expr_scope, param, { expr.getPosition() }
				),
				result_type
			);
		}

		void visitTernaryOperatorExpr(
			const helios::code::TernaryOperatorExpr& ternary_expr
		) override {
			// Get info about the target.
			const auto result_type     = ternary_expr.expression_type.getValueType();
			const auto target_location = function.addTmp(result_type, expr_scope);

			auto build_case_block
			    = [this, &target_location](hc::Expr& case_expr, const std::string_view block_name) {
					  auto block = function.newBlock(block_name);
					  block->setTerminator(
						  { Operation::Jump, {}, { continuation->getID() }, {}, expr_scope }
					  );
					  auto assign_hole = block->addHole();

					  auto lowered_block = lowerSubExpr(case_expr, block);

					  lowered_block.storeResultInGivenPlace(
						  MIRPlace(target_location),
						  assign_hole,
						  { flagConstruct(target_location) },
						  expr_scope,
						  {}
					  );


					  return lowered_block.begin;
				  };

			auto else_block = build_case_block(*ternary_expr.if_false, "ternary.else");
			auto then_block = build_case_block(*ternary_expr.if_true, "ternary.then");

			// Build branching.
			auto condition_block   = function.newBlock("ternary.cond");
			auto lowered_condition = lowerSubExpr(*ternary_expr.condition, condition_block);


			condition_block->setTerminator(
				{
					Operation::Branch,
					{},
					{ lowered_condition.getResult(function),
					  then_block->getID(),
					  else_block->getID() },
					{},
					expr_scope,
					{},
					{ ternary_expr.getPosition() },
				}
			);

			// Return (always value).
			valueOutput(lowered_condition.begin, target_location);
		}

		void visitTupleExpr(const hc::TupleExpr& expr) override {
			// Tuple packing is a call to implicit tuple constructor
			auto call = continuation->addHole();

			auto                  current = continuation;
			std::vector<MIRValue> args;
			args.reserve(1 + expr.elements.size());  // ctor + each element

			auto ctor_symid = expr.tuple_ctor_symbol;
			args.emplace_back(MIRFunctionLiteral{ ctor_symid });

			std::vector<OperationFlag> flags;
			for (const auto& element: expr.elements | std::views::reverse) {
				auto lowered_element = lowerSubExpr(*element, current);
				args.push_back(lowered_element.getResultAndTakeOwnership(function, flags));
				current = lowered_element.begin;
			}
			std::reverse(args.begin() + 1, args.end());

			return noValueOutput(
				current,
				call,
				Instruction{
					Operation::Call, {}, args, flags, expr_scope, {}, { expr.getPosition() } },
				expr.expression_type.getValueType()
			);
		}

		template<class ProjectionFor>
		void lowerInPlaceConstruction(
			const tsh::ValueType<>&                 dest_type,
			const std::vector<base::Box<hc::Expr>>& values,
			ProjectionFor                           projection_for,
			base::Optional<dia::StablePosition>     position
		) {
			// We create a tmp, but we don't check use before init, as the value is never inited.
			auto dest = function.addTmp(dest_type, expr_scope);
			dest->lifetime_flags |= LifetimeFlag::NoMoveStatusValidation;
			auto current = continuation;

			if (values.empty()) {
				continuation->addInstruction(Instruction(
					Operation::Nop, {}, {}, { flagConstruct(dest) }, expr_scope, {}, { position }
				));
				valueOutput(continuation, MIRValue{ dest });
				return;
			}

			// The chain is built back-to-front, so the first iteration lowers the store that runs
			// last. Only that store constructs the destination — before it, the value is still
			// partially uninitialized.
			for (usize i: std::views::iota(usize{ 0 }, values.size()) | std::views::reverse) {
				const bool is_last_store = i + 1 == values.size();

				auto element_place = projection_for(MIRPlace(dest), i);
				auto store_hole    = current->addHole();
				auto value_result  = lowerSubExpr(*values[i], current);
				value_result.storeResultInGivenPlace(
					element_place,
					store_hole,
					is_last_store ? std::vector{ flagConstruct(dest) }
					              : std::vector<OperationFlag>{},
					expr_scope,
					{ position }
				);
				current = value_result.begin;
			}

			valueOutput(current, MIRValue{ dest });
		}

		/**
		 * @brief Lowers a static array construction that got a single value for all of its
		 * elements as a loop storing that value into every element.
		 *
		 * The generated shape, where `dest` is the constructed array and `i` the counter:
		 * ```
		 * entry: i = 0                                              -> jump cond
		 * cond:  cond_tmp = i < size                                -> branch cond_tmp ? body :
		 * continuation body:  dest[i] = <value>; <per_element_body>; i = i + 1   -> jump cond
		 * ```
		 */
		void lowerArrayFillLoop(
			const tsh::ValueType<>&                                dest_type,
			const hc::Expr&                                        value,
			usize                                                  size,
			const base::Optional<base::CSharedBox<hc::CodeBlock>>& per_element_body,
			base::Optional<dia::StablePosition>                    position
		) {
			auto& ctx = function.getContext();

			// We create a tmp, but we don't check use before init, as the value is never inited.
			auto dest = function.addTmp(dest_type, expr_scope);
			dest->lifetime_flags |= LifetimeFlag::NoMoveStatusValidation;

			// Container sizes and indices are signed, so the counter is too.
			const auto counter_type
			    = tsh::getIntegralType(ctx, 64, tsh::IntegralAbstractType::Signedness::Signed);
			auto counter = function.addTmp(tsh::ValueType<>::direct(counter_type), expr_scope);

			auto counter_constant = [&](usize constant) {
				return MIRValue{ MIRConstant{
					ctv::CompileTimeValue{ ctv::NumericValue::createOfType(counter_type, constant)
					                           .expect("i64 numeric value creation failed") } } };
			};

			auto cond_block = function.newBlock("array_fill.cond");
			auto body_block = function.newBlock("array_fill.body");

			// The body is assembled in reverse execution order, so the increment goes in first.
			body_block->setTerminator(
				{ Operation::Jump, {}, { cond_block->getID() }, {}, expr_scope }
			);
			body_block->addInstruction(Instruction(
				Operation::IntegerAdd,
				MIRPlace(counter),
				{ MIRValue(counter), counter_constant(1) },
				{ flagReinit(counter) },
				expr_scope,
				{},
				{ position }
			));

			// Temporaries of the value expression get their own scope, so that they are destructed
			// at the end of every iteration instead of piling up over the whole loop.
			auto body_scope = function.newScope(expr_scope);

			auto store_continuation = body_block;
			if_opt_some(per_element_body, body) {
				store_continuation
				    = lowerCodeBlock(*body, body_block, function, body_scope, targets).begin;
			}

			auto store_hole   = store_continuation->addHole();
			auto value_result = lowerExpr(value, store_continuation, function, body_scope, targets);
			value_result.storeResultInGivenPlace(
				MIRPlace(dest).withIndex(MIRValue(counter)), store_hole, {}, body_scope, { position }
			);

			auto condition = function.addConditionTmp(expr_scope);
			cond_block->addInstruction(Instruction(
				Operation::IntegerLt,
				MIRPlace(condition),
				{ MIRValue(counter), counter_constant(size) },
				{ flagConstruct(condition) },
				expr_scope,
				{},
				{ position }
			));
			cond_block->setTerminator(Instruction(
				Operation::Branch,
				{},
				{ MIRValue(condition), value_result.begin->getID(), continuation->getID() },
				{},
				expr_scope,
				{},
				{ position }
			));

			// The array is only fully constructed once the loop is over, so the flag sits on the
			// first instruction executed after it.
			continuation->addInstruction(Instruction(
				Operation::Nop, {}, {}, { flagConstruct(dest) }, expr_scope, {}, { position }
			));

			auto entry_block = function.newBlock("array_fill.entry");
			entry_block->addInstruction(Instruction(
				Operation::Assign,
				MIRPlace(counter),
				{ counter_constant(0) },
				{ flagConstruct(counter) },
				expr_scope,
				{},
				{ position }
			));
			entry_block->setTerminator(
				{ Operation::Jump, {}, { cond_block->getID() }, {}, expr_scope }
			);

			valueOutput(entry_block, MIRValue{ dest });
		}

		void visitCreateAggregateExpr(const hc::CreateAggregateExpr& expr) override {
			auto& ctx = function.getContext();

			const bool is_static_array = expr.type.getKind() == tsh::Kind::StaticArray;

			// Static arrays project by index, every other aggregate projects by field.
			if (is_static_array) {
				auto array_type = expr.type.as<tsh::StaticArrayAbstractType>();

				// A single value for a multi-element static array fills all of its elements.
				if (expr.values.size() == 1 and array_type.getSize() > 1) {
					lowerArrayFillLoop(
						expr.expression_type.getValueType(),
						*expr.values.front(),
						array_type.getSize(),
						expr.per_element_body,
						expr.getPosition()
					);
					return;
				}

				CORE_ASSERT(
					expr.per_element_body.empty(),
					"A per-element body is only valid for a static array in a loop."
				);
				CORE_ASSERT(
					array_type.getSize() == expr.values.size(),
					"CreateAggregateExpr value count must match the static array's size, unless it "
					"is a single value filling the whole array."
				);

				lowerInPlaceConstruction(
					expr.expression_type.getValueType(),
					expr.values,
					[](const MIRPlace& base, usize i) {
						auto index = MIRValue{ MIRConstant{
							ctv::CompileTimeValue{ ctv::NumericValue{ static_cast<i64>(i) } } } };
						return base.withIndex(index);
					},
					expr.getPosition()
				);
				return;
			}

			CORE_ASSERT(
				expr.per_element_body.empty(),
				"A per-element body is only valid for a static array in a loop."
			);

			// Field symbols of the aggregate, in declaration order — one per value.
			auto                       interface = expr.type.getInterface(ctx);
			std::vector<helios::SymID> field_symbols;
			for (const auto& field: interface->getFieldsView())
				field_symbols.push_back(field.getSymbol());
			CORE_ASSERT(
				field_symbols.size() == expr.values.size(),
				"CreateAggregateExpr value count must match the aggregate's field count."
			);

			lowerInPlaceConstruction(
				expr.expression_type.getValueType(),
				expr.values,
				[&](const MIRPlace& base, usize i) -> MIRPlace {
					return base.withField(ctx, field_symbols[i]);
				},
				expr.getPosition()
			);
		}

		void visitVariantTypeConstructorExpr(const hc::VariantTypeConstructorExpr& expr) override {
			auto result_type = expr.expression_type.getValueType();
			CORE_ASSERT(
				result_type.getType().getKind() == tsh::Kind::Meta,
				"Expression type in Variant Type Constructor should be meta"
			);

			auto hole = continuation->addHole();

			BlockBuilderRef       current = continuation;
			std::vector<MIRValue> subtype_values;
			subtype_values.reserve(expr.subtypes.size());

			for (const auto& element: expr.subtypes | std::views::reverse) {
				auto elem_lowered = lowerSubExpr(*element, current);
				subtype_values.push_back(elem_lowered.getResult(function));
				current = elem_lowered.begin;
			}
			std::ranges::reverse(subtype_values);

			noValueOutput(
				current,
				hole,
				Instruction(
					Operation::MetaTypeOperation,
					{},
					subtype_values,
					{},
					expr_scope,
					MetaParameters{ MetaKind::CreateVariant },
					{ expr.getPosition() }
				),
				result_type
			);
			return;
		}

		void visitOptionalTypeConstructorExpr(const hc::OptionalTypeConstructorExpr& expr) override {
			auto result_type = expr.expression_type.getValueType();
			CORE_ASSERT(
				result_type.getType().getKind() == tsh::Kind::Meta,
				"Expression type in Optional Type Constructor should be meta"
			);

			auto hole = continuation->addHole();

			auto value_type_lowered = lowerSubExpr(*expr.value_type, continuation);

			noValueOutput(
				value_type_lowered.begin,
				hole,
				Instruction(
					Operation::MetaTypeOperation,
					{},
					{ value_type_lowered.getResult(function) },
					{},
					expr_scope,
					MetaParameters{ MetaKind::CreateOptional },
					{ expr.getPosition() }
				),
				result_type
			);
			return;
		}

		void visitVariantConstructExpr(const hc::VariantConstructExpr& expr) override {
			auto result_type = expr.expression_type.getValueType();
			CORE_ASSERT(
				result_type.getType().getKind() == tsh::Kind::Variant,
				"VariantConstructExpr must produce a variant"
			);
			const auto alternative_type
			    = result_type.getType().as<tsh::VariantAbstractType>().getMember(
					expr.alternative_index
				);

			auto hole    = continuation->addHole();
			auto lowered = lowerSubExpr(*expr.inner, continuation);

			std::vector<OperationFlag> flags;
			const auto                 payload = lowered.getResultAndTakeOwnership(function, flags);
			return noValueOutput(
				lowered.begin,
				hole,
				Instruction{ Operation::VariantConstruct,
				             {},
				             { payload },
				             std::move(flags),
				             expr_scope,
				             VariantParameters{ .alternative_index = expr.alternative_index,
				                                .alternative_type  = alternative_type },
				             { expr.getPosition() } },
				result_type
			);
		}

		void visitMatchExpr(const hc::MatchExpr& expr) override {
			auto&      ctx          = function.getContext();
			const auto variant_type = expr.subject->expression_type.getValueType()
			                              .getType()
			                              .as<tsh::VariantAbstractType>();

			// Every case writes its value here, so the match has one result whichever arm ran.
			const auto result_type     = expr.expression_type.getValueType();
			const auto target_location = function.addTmp(result_type, expr_scope);

			struct PendingProjection final {
				BlockBuilder::InstructionHole hole;
				usize                         alternative_index;
				MIRLocalMutRef                payload_ptr;
			};

			std::vector<PendingProjection> pending_projections;

			// Cases are tried in order, but the chain is built backwards, so that a case can name
			// the one it falls through to. `next_entry` is where a failed test goes.
			BlockID                         next_entry = continuation->getID();
			base::Optional<BlockBuilderRef> first_entry;

			for (const auto& match_case: expr.cases | std::views::reverse) {
				// Nothing recorded yet means this is the last case in source order.
				const bool is_last_case = !first_entry.has_value();

				// Result block: evaluate the case's value into the shared result, then join.
				auto                           case_scope = expr_scope;
				auto                           case_frame = function.openLocalFrame();
				base::Optional<MIRLocalMutRef> binding_local;
				if_opt_some(match_case.binding, binding) {
					binding_local.emplace(function.addLocal(binding));
					binding_local.value()->lifetime_flags |= LifetimeFlag::NoShadowingValidation;
					binding_local.value()->setLifetimeScope(case_scope);
				}

				auto body_end = function.newBlock("match.case.result");
				body_end->setTerminator(
					{ Operation::Jump, {}, { continuation->getID() }, {}, case_scope }
				);
				auto assign_hole = body_end->addHole();
				auto lowered_result
				    = lowerExpr(*match_case.result, body_end, function, case_scope, targets);

				// The cases are mutually exclusive, so each one initializes the result rather
				// than overwriting a live value - which is what the construct flag records.
				lowered_result.storeResultInGivenPlace(
					MIRPlace(target_location),
					assign_hole,
					{ flagConstruct(target_location) },
					case_scope,
					{ expr.getPosition() }
				);
				auto case_entry = lowered_result.begin;

				base::Optional<MIRLocalMutRef>   payload_ptr;
				base::Optional<tsh::ValueType<>> alternative_type;

				if_opt_some(match_case.alternative_index, index) {
					alternative_type = variant_type.getMember(index);
				}

				// A match covers its subject exhaustively, so the last case is bound to match and
				// needs no test.
				bool tests_alternative = match_case.alternative_index.has_value() && !is_last_case;
				bool binds_to_variable
				    = match_case.binding.has_value() || match_case.shouldBindToTemporary(ctx);
				bool projects_payload = tests_alternative || binds_to_variable;

				auto test_block = function.newBlock("match.case.test");


				if (projects_payload) {
					const auto pointer_type = tsh::ValueType<>::direct(
						function.getContext().query<tsh::QueryPointerType>(
							{ .pointee = alternative_type.value(),
							  .access  = tsh::ViewAccess::ReadWrite }
						)
					);
					payload_ptr = function.addTmp(pointer_type, expr_scope);

					pending_projections.emplace_back(
						PendingProjection{
							.hole              = test_block->addHole(),
							.alternative_index = match_case.alternative_index.value(),
							.payload_ptr       = payload_ptr.value(),
						}
					);
				}

				if (binds_to_variable) {
					auto bound_local = [&] -> MIRLocalRef {
						if_opt_some(binding_local, local) return local;
						return function.addTmp(match_case.constraint_type.value(), case_scope);
					}();

					MIRValue bound_value = [&](tsh::ReferenceKind binding_ref,
					                           tsh::ReferenceKind alternative_ref) -> MIRValue {
						using tsh::ReferenceKind::Direct;
						using tsh::ReferenceKind::Ref;
						if (binding_ref == Direct && alternative_ref == Direct)
							return { MIRPlace(payload_ptr.value()).withDeref() };
						if (binding_ref == Direct && alternative_ref != Direct)
							return { MIRPlace(payload_ptr.value()).withDeref().withDeref() };
						if (binding_ref != Direct && alternative_ref == Direct)
							return MIRValue{ payload_ptr.value() };
						if (binding_ref != Direct && alternative_ref != Direct)
							return { MIRPlace(payload_ptr.value()).withDeref() };
						CORE_UNREACHABLE();
					}(bound_local->type.getRefKind(), alternative_type.value().getRefKind());

					case_entry->addInstruction(Instruction(
						Operation::Assign,
						MIRPlace(bound_local),
						{ std::move(bound_value) },
						{ flagConstruct(bound_local) },
						case_scope,
						{},
						{ expr.getPosition() }
					));
				}

				// Every case gets a test block, even when there is nothing to test. It keeps the
				// chain uniform, and an empty block folds away later.
				if (tests_alternative)
					test_block->setTerminator(Instruction(
						Operation::BranchIfNull,
						{},
						{
							MIRValue{ payload_ptr.value() },
							MIRValue{ next_entry },
							MIRValue{ case_entry->getID() },
						},
						{},
						expr_scope,
						{},
						{ expr.getPosition() }
					));
				else
					test_block->setTerminator(
						{ Operation::Jump, {}, { case_entry->getID() }, {}, expr_scope }
					);

				next_entry  = test_block->getID();
				first_entry = test_block;
			}

			CORE_ASSERT(first_entry.has_value(), "A match has to have at least one case.");

			tsh::ValueType<> subject_type = expr.subject->expression_type.getValueType();
			const bool subject_is_direct  = subject_type.getRefKind() == tsh::ReferenceKind::Direct;

			base::Optional<BlockBuilder::InstructionHole> assign_ref_subject;
			base::Optional<MIRLocalRef>                   ref_subject_local;

			if (subject_is_direct) {
				assign_ref_subject = first_entry.value()->addHole();
				ref_subject_local
				    = function.addTmp(subject_type.toRef(tsh::ViewAccess::ReadWrite), expr_scope);
			}

			auto       assign_subject = first_entry.value()->addHole();
			const auto subject_local  = function.addTmp(subject_type, expr_scope);

			// The subject temporary never runs a destructor. That is only sound when the payload
			// is owned elsewhere (a reference subject), or when every alternative that has one is
			// handed over to a case.
			CORE_ASSERT(
				[&] {
					if (subject_type.getRefKind() != tsh::ReferenceKind::Direct) return true;

					const auto        num_alternatives = variant_type.getUnderlyingTypes().size();
					std::vector<bool> consumed(num_alternatives, false);
					for (const auto& match_case: expr.cases) {
						if (match_case.alternative_index) {
							auto index      = match_case.alternative_index.value();
							consumed[index] = match_case.binding.has_value()
						                   || match_case.shouldBindToTemporary(ctx);
						}
					}
					for (usize i = 0; i < num_alternatives; i++)
						if (not consumed[i]
					        and not variant_type.getMember(i).isTriviallyDestructible(ctx))
							return false;
					return true;
				}(),
				"An owning `match` has to hand every alternative that has a destructor over to a "
				"case, otherwise its payload would leak."
			);
			subject_local->lifetime_flags |= LifetimeFlag::NoDestructor;

			// The subject goes into the block the chain starts at.
			// Its instructions are added after the holes were reserved, so they end
			// up ahead of them.
			auto lowered_subject
			    = lowerExpr(*expr.subject, first_entry.value(), function, expr_scope, targets);


			lowered_subject.storeResultInGivenPlace(
				MIRPlace{ subject_local },
				assign_subject,
				{ flagConstruct(subject_local) },
				expr_scope,
				{}
			);

			MIRValue subject_val = MIRPlace{ subject_local };

			if (subject_is_direct) {
				assign_ref_subject->fill(
					{
						Operation::AddressOf,
						*ref_subject_local,
						{ subject_val },
						{ flagConstruct(*ref_subject_local) },
						expr_scope,
					}
				);
				subject_val = MIRPlace{ *ref_subject_local };
			}

			for (auto& projection: pending_projections) {
				const auto  alternative_type = variant_type.getMember(projection.alternative_index);
				Instruction project_instr{ Operation::VariantTryProject,
				                           { projection.payload_ptr },
				                           { subject_val },
				                           { flagConstruct(projection.payload_ptr) },
				                           expr_scope,
				                           VariantParameters{
											   .alternative_index = projection.alternative_index,
											   .alternative_type  = alternative_type },
				                           { expr.getPosition() } };
				projection.hole.fill(std::move(project_instr));
			}

			valueOutput(lowered_subject.begin, MIRValue{ MIRPlace(target_location) });
		}

		void visitAccessExpr(const hc::AccessExpr& expr) override {
			auto       sub_result = lowerSubExpr(*expr.base, continuation);
			const auto sub_begin  = sub_result.begin;
			auto       sub_value  = sub_result.getResult(function);

			variant_match(std::move(sub_value.getVariant())) {
				variant_case(MIRPlace, place) {
					valueOutput(sub_begin, place.withField(function.getContext(), expr.field));
				}
				variant_default {
					// Access base is not a place.
					CORE_UNREACHABLE();
				}
			}
		}

		void visitIndexExpr(const hc::IndexExpr& expr) override {
			const auto base_type = expr.base->expression_type.getValueType().getType();
			const auto base_kind = base_type.getKind();

			if (base_kind == tsh::Kind::Meta) {
				// @TODO: #1918 Implement that.
				function.getContext().log<dia::NotYetImplementedCodeError>(
					"Creating a static array type at runtime is not supported yet.",
					expr.getPosition()
				);
				query::throwFailed();
			}

			// Slices store their data behind a `ptr` field, so indexing them is
			// `Field(ptr) -> Index`. Static arrays and many-pointers index directly.
			auto element_place = [&](const MIRPlace& place, const MIRValue& index_val) -> MIRPlace {
				auto& ctx = function.getContext();
				switch (base_kind) {
				case tsh::Kind::Slice: {
					auto slice_data = ctx.query<helios::QuerySliceTypeData>(base_type);
					return place.withField(ctx, slice_data->ptr).withIndex(index_val);
				}
				case tsh::Kind::StaticArray:
				case tsh::Kind::ManyPointer:
				case tsh::Kind::CPointer:
					return place.withIndex(index_val);
				default:
					CORE_PANIC("IndexExpr base must be an indexable type");
				}
			};

			// Many-pointers and c-pointers have no length, so they cannot be bounds-checked and
			// are lowered directly.
			if (base_kind == tsh::Kind::ManyPointer or base_kind == tsh::Kind::CPointer) {
				auto lowered_index = lowerSubExpr(*expr.index, continuation);
				auto index_val     = lowered_index.getResult(function);

				auto [base_begin, base_place]
				    = lowerSubExprAsPlace(*expr.base, lowered_index.begin);
				valueOutput(base_begin, element_place(base_place, index_val));
				return;
			}

			// The length of the indexed array - slices read their `len` field, static arrays use
			// their compile-time size.
			auto array_length = [&](const MIRPlace& place) -> MIRValue {
				auto& ctx = function.getContext();
				switch (base_kind) {
				case tsh::Kind::Slice: {
					auto slice_data = ctx.query<helios::QuerySliceTypeData>(base_type);
					return place.withField(ctx, slice_data->len);
				}
				case tsh::Kind::StaticArray: {
					const auto size = base_type.as<tsh::StaticArrayAbstractType>().getSize();
					return MIRValue{ MIRConstant{
						ctv::CompileTimeValue{ ctv::NumericValue{ static_cast<i64>(size) } } } };
				}
				default:
					CORE_PANIC("Bounds check requires a sized array type");
				}
			};

			// Now, before the index projection, perform the bounds check.
			auto bounds_check_fail_block = function.newBlock("bounds_check.fail");
			auto bounds_check_cond_block = function.newBlock("bounds_check.cond");
			auto entry_block             = function.newBlock("bounds_check.entry");
			entry_block->setTerminator(
				Instruction{
					Operation::Jump, {}, { bounds_check_cond_block->getID() }, {}, expr_scope }
			);

			auto lowered_index = lowerSubExpr(*expr.index, entry_block);
			auto index_val     = lowered_index.getResult(function);

			auto [base_begin, base_place] = lowerSubExprAsPlace(*expr.base, lowered_index.begin);

			boundsCheck(
				{ .condition_block = bounds_check_cond_block,
				  .fail_block      = bounds_check_fail_block,
				  .ok_block        = continuation,
				  .function        = function,
				  .scope           = expr_scope },
				index_val,
				array_length(base_place),
				expr.getPosition()
			);

			valueOutput(base_begin, element_place(base_place, index_val));
		}

		void visitSequenceExpr(const hc::SequenceExpr& expr) override {
			auto result = lowerSubExpr(*expr.expressions.back(), continuation);
			for (const auto& discarded:
			     expr.expressions | std::views::reverse | std::views::drop(1)) {
				auto discarded_scope = function.newScope(expr_scope);
				auto lowered
				    = lowerExpr(*discarded, result.begin, function, discarded_scope, targets);
				std::ignore  = lowered.getResult(function);
				result.begin = lowered.begin;
			}
			output(std::move(result));
		}

		void visitChainComparisonExpr(const hc::ChainComparisonExpr& chain_expr) override {
			auto lower_subexpr_with_result
			    = [this](CRef<hc::Expr> expression, BlockBuilderRef next_block) {
					  auto lowered = lowerSubExpr(*expression, next_block);
					  return std::pair{ lowered.begin, lowered.getResult(function) };
				  };

			// Place for a comparison instruction
			auto last_comparison_block = function.newBlock("chain_cmp.end");

			// After the last comparison, continue regardless of the result.
			last_comparison_block->setTerminator(
				Instruction{ Operation::Jump, {}, { continuation->getID() }, {}, expr_scope }
			);

			// The result of evaluating the expression (result of the last evaluated sub-expression).
			auto boolean_output
			    = function.addTmp(chain_expr.expression_type.getValueType(), expr_scope);

			// Now, build the proper comparisons in reverse order.
			auto  next_block = continuation;
			usize comps_left = chain_expr.comparisons.size();
			for (auto& comp: chain_expr.comparisons | std::views::reverse) {
				comps_left--;
				// First, prepare the block.
				// If the comparison is the last one (next_block == continuation), we jump to the
				// continuation regardless of the result. Otherwise, we branch to the next comparison
				// if the result is true, and to the continuation if the results is false.
				auto comparison_block = function.newBlock("chain_cmp");
				if (next_block->getID() == continuation->getID()) {
					comparison_block->setTerminator(
						Instruction{
							Operation::Jump,
							{},
							{ continuation->getID() },
							{},
							expr_scope,
						}
					);
				} else {
					comparison_block->setTerminator(
						Instruction{
							Operation::Branch,
							{},
							{ boolean_output, next_block->getID(), continuation->getID() },
							{},
							expr_scope,
						}
					);
				}
				auto comparison_hole = comparison_block->addHole();

				// Now, lower the comparison
				auto [comp_cont, comp_res]
				    = lower_subexpr_with_result(comp.ref(), comparison_block);

				// Finally, fill in the comparison instruction.
				// Remember to set construction flag for boolean_output only for the first comparison.
				comparison_hole.fill(
					Instruction{
						Operation::Assign,
						{ boolean_output },
						{ comp_res },
						comps_left == 0 ? std::vector{ flagConstruct(boolean_output) }
						                : std::vector<OperationFlag>{},
						expr_scope,
						{},
						{ comp->getPosition() },
					}
				);
				next_block = comp_cont;
			}

			// Now next_block is the starting block of the first comparison.
			valueOutput(next_block, boolean_output);
		}

		/**
		 * @brief Lowers a call of @p operation with the given @p arguments.
		 *
		 * @p lower_callee produces the callee value, which becomes the first argument of the
		 * instruction. It may lower code before the arguments into the passed continuation, so that
		 * the callee is evaluated first.
		 */
		template<std::invocable<BlockBuilderRef&> CalleeLowering>
		void lowerCall(
			const hc::Expr&                   expr,
			const std::vector<Box<hc::Expr>>& arguments,
			Operation                         operation,
			CalleeLowering                    lower_callee
		) {
			bool never_returns
			    = expr.expression_type.getValueType().getType().getKind() == tsh::Kind::Void;

			if (never_returns) {
				auto call_block = function.newBlock("call.diverging");
				call_block->setTerminator(
					{ Operation::Unreachable, {}, {}, {}, expr_scope, {}, {} }
				);
				continuation = call_block;
			}

			auto call = continuation->addHole();

			auto                  sub_continuation = continuation;
			std::vector<MIRValue> args;

			std::vector<OperationFlag> flags;
			for (const auto& arg: arguments | std::views::reverse) {
				auto arg_lowered = lowerSubExpr(*arg, sub_continuation);
				args.push_back(arg_lowered.getResultAndTakeOwnership(function, flags));
				sub_continuation = arg_lowered.begin;
			}
			std::ranges::reverse(args);
			args.insert(args.begin(), lower_callee(sub_continuation));

			auto result = ExprLowerRes(
				sub_continuation,
				ExprLowerRes::Finalizer(
					call,
					Instruction{
						operation, {}, args, flags, expr_scope, {}, { expr.getPosition() } },
					expr.expression_type.getValueType()
				)
			);

			if (never_returns)
				// This is needed, because the consumer may assign the result (void) to a value
				// (non-void) But if we create a value, we fills this assignment hole with our
				// assigment to void tempoarary, then the consumer assignment to non-void type is
				// after the panic, unreachable.
				valueOutput(sub_continuation, result.getResult(function));
			else
				output(std::move(result));
		}

		void visitCallExpr(const hc::CallExpr& expr) override {
			auto callee_symid = helios::getIdentifierExprFunctionID(expr.callee.ref());
			if (callee_symid.has_value()) {
				lowerCall(expr, expr.arguments, Operation::Call, [&](BlockBuilderRef&) -> MIRValue {
					return MIRFunctionLiteral{ callee_symid.value() };
				});
				return;
			}

			lowerCall(
				expr,
				expr.arguments,
				Operation::IndirectCall,
				[&](BlockBuilderRef& sub_continuation) -> MIRValue {
					auto callee_lowered = lowerSubExpr(*expr.callee, sub_continuation);
					auto callee         = callee_lowered.getResult(function);
					sub_continuation    = callee_lowered.begin;
					return callee;
				}
			);
		}

		void visitFunctionTypeExpr(const hc::FunctionTypeExpr& expr) override {
			function.getContext().log<dia::NotYetImplementedCodeError>(
				"Creating a function type at runtime is not supported yet.", expr.getPosition()
			);
			query::throwFailed();
		}

		/**
		 * @brief Whether the cast hands a `ptr T` over to a `box T`.
		 *
		 * A box is represented by the pointer to its storage, so no bits change - but the box
		 * owns that storage from here on, and only a place typed `box T` is given a destructor.
		 * That makes it a re-typing move rather than an empty cast. Only the generated box
		 * construction does this, `as` cannot express it in the source language.
		 */
		bool isBoxFromPointerCast(const hc::CastExpr& expr) {
			const auto source_type = expr.source_expr->expression_type.getValueType();
			return source_type.getRefKind() == tsh::ReferenceKind::Direct
			    && source_type.getType().getKind() == tsh::Kind::Pointer
			    && expr.target_type.getRefKind() == tsh::ReferenceKind::Box;
		}

		/**
		 * @brief Whether the cast is from a `ref T` into a `cptr U`.
		 *
		 * If the source lowers to an `AddressOf`, it is retyped to `cptr U`, which eliminates the
		 * intermediate duckling pointer temporary: `tmp1: cptr U = addressof val`, instead of
		 * `tmp1: ref T = addressof val; tmp2: cptr U = cast tmp1`.
		 */
		bool isRefToCptrCast(const hc::CastExpr& expr) {
			return expr.source_expr->expression_type.getValueType().getRefKind()
			        == tsh::ReferenceKind::Ref
			    && expr.target_type.getType().getKind() == tsh::Kind::CPointer;
		}

		void visitCastExpr(const hc::CastExpr& expr) override {
			// If the cast doesn't involves temporaries, it's safe to just lower the source.
			if (not expr.castCreatesTemporary()) {
				output(lowerSubExpr(*expr.source_expr, continuation));
				return;
			}

			auto hole    = continuation->addHole();
			auto lowered = lowerSubExpr(*expr.source_expr, continuation);

			if (isBoxFromPointerCast(expr)) {
				const auto res_move = lowered.getResult(function);
				return noValueOutput(
					lowered.begin,
					hole,
					Instruction{ Operation::Assign,
					             {},
					             { res_move },
					             {},
					             expr_scope,
					             {},
					             { expr.getPosition() } },
					expr.expression_type.getValueType()
				);
			}

			if (isRefToCptrCast(expr)) {
				if (auto* val = std::get_if<ExprLowerRes::Finalizer>(&lowered.value);
				    val && val->instr.operation == Operation::AddressOf) {
					hole.fillNop(expr_scope);
					val->type = expr.target_type;
					output(std::move(lowered));
					return;
				}
			}

			const auto res_lowered = lowered.getResult(function);
			return noValueOutput(
				lowered.begin,
				hole,
				Instruction{
					Operation::Cast,
					{},
					{ res_lowered },
					{},
					expr_scope,
					CastParameters{ .source_type = expr.source_expr->expression_type.getValueType(),
					                .target_type = expr.target_type },
					{ expr.getPosition() } },
				expr.expression_type.getValueType()
			);
		}

		void visitMoveExpr(const hc::MoveExpr& expr) override {
			// `move x` yields the value of `x` and marks the source local as moved-out, so any
			// later use is flagged by the move state/use-after-move analysis. The `Move` flag has
			// to sit on an instruction that reads the local, and which instruction that is depends
			// on who consumes the result, so the hole reserved here is only a fallback if no one
			// consumes the value.
			auto hole          = continuation->addHole();
			auto lowered_inner = lowerSubExpr(*expr.inner, continuation);

			// An rvalue is not stored in any place yet, so there is no source to mark as moved out.
			// We forward the result directly so the consumer can put the value in its final
			// destination right away, so `var b = implicit_move make()` stays a single instruction
			// instead of:
			// ```
			// temp = implicit_move make();
			// b = move temp;
			// ```
			auto inner_val_opt = lowered_inner.getResultIfStored();
			if (inner_val_opt.empty()) {
				hole.fillNop(expr_scope);
				output(std::move(lowered_inner));
				return;
			}
			const auto inner_val = inner_val_opt.value();

			// Moving anything that is not a plain local place (e.g. a temporary) has no source to
			// mark, so just forward the value unchanged.
			if (not inner_val.isLocal() or inner_val.get<mir::MIRPlace>().hasProjections()) {
				function.getContext().log<dia::NotYetImplementedCodeError>(
					"Moving from a non-local place is not supported yet.", expr.inner->getPosition()
				);
				query::throwFailed();
				return;
			}

			movedValueOutput(
				lowered_inner.begin,
				hole,
				inner_val,
				inner_val.get<MIRPlace>().getBase<MIRLocalRef>(),
				expr.expression_type.getValueType(),
				{ expr.getPosition() }
			);
		}

		void visitRefOfExpr(const hc::RefOfExpr& expr) override {
			const auto& inner_type = expr.inner->expression_type.getValueType();

			if (inner_type.getRefKind() == tsh::ReferenceKind::Direct) {
				auto       hole          = continuation->addHole();
				auto       lowered_inner = lowerSubExpr(*expr.inner, continuation);
				const auto res_inner     = lowered_inner.getResult(function);
				const auto result_type   = expr.expression_type.getValueType();

				noValueOutput(
					lowered_inner.begin,
					hole,
					Instruction(
						Operation::AddressOf,
						{},
						{ res_inner },
						{},
						expr_scope,
						{},
						{ expr.getPosition() }
					),
					result_type
				);
			} else {
				// If a reference of box or ref is taken, no `AddressOf` instruction is inserted.
				output(lowerSubExpr(*expr.inner, continuation));
			}
		}

		void visitPtrOfExpr(const hc::PtrOfExpr& expr) override {
			// `ptrof` never collapses, so the address is always taken, whatever the reference kind
			// of the operand is.
			auto       hole          = continuation->addHole();
			auto       lowered_inner = lowerSubExpr(*expr.inner, continuation);
			const auto res_inner     = lowered_inner.getResult(function);

			noValueOutput(
				lowered_inner.begin,
				hole,
				Instruction(
					Operation::AddressOf, {}, { res_inner }, {}, expr_scope, {}, { expr.getPosition() }
				),
				expr.expression_type.getValueType()
			);
		}

		void visitDerefExpr(const hc::DerefExpr& expr) override {
			// Dereferencing a fresh reference to a place is that place, e.g. `arr[5] = x` on a
			// static array, so no reference is materialised.
			if (const auto* ref_of = dynamic_cast<const hc::RefOfExpr*>(expr.inner.get());
			    ref_of != nullptr
			    and ref_of->inner->expression_type.getValueType().getRefKind()
			            == tsh::ReferenceKind::Direct) {
				output(lowerSubExpr(*ref_of->inner, continuation));
				return;
			}

			auto lowered_inner = lowerSubExpr(*expr.inner, continuation);
			auto value         = lowered_inner.getResult(function);

			variant_match(std::move(value.getVariant())) {
				variant_case(MIRPlace, place) {
					valueOutput(lowered_inner.begin, place.withDeref());
				}
				variant_default {
					// Deref base is not a place.
					CORE_UNREACHABLE();
				}
			}
		}

		void visitDefaultValueExpr(const hc::DefaultValueExpr& expr) override {
			auto hole = continuation->addHole();
			noValueOutput(
				continuation,
				hole,
				Instruction(Operation::ZeroInitialize, {}, {}, {}, expr_scope),
				expr.expression_type.getValueType()
			);
		}

		void visitLiftToTypeExpr(const hc::LiftToTypeExpr& expr) override {
			auto result = lowerAndLiftToType(*expr.value_expr, continuation);
			valueOutput(result.begin, result.getResult(function));
		}

		void visitBlockExpr(const hc::BlockExpr& expr) override {
			if (expr.tail.empty()) {
				auto lowered_block
				    = lowerStmt(*expr.block, continuation, function, expr_scope, targets);
				valueOutput(
					lowered_block.begin, MIRValue{ MIRConstant{ ctv::CompileTimeValue::UnitCTV() } }
				);
				return;
			}

			const auto result_type     = expr.expression_type.getValueType();
			const auto target_location = function.addTmp(result_type, expr_scope);

			// The tail shares the scope of the block, so the locals it reads are still alive.
			auto block_scope = function.newScope(expr_scope);
			auto tail_end    = function.newBlock("block.expr.result");
			tail_end->setTerminator(
				{ Operation::Jump, {}, { continuation->getID() }, {}, block_scope }
			);
			auto assign_hole = tail_end->addHole();

			auto lower_tail = [&] {
				auto lowered_tail
				    = lowerExpr(*expr.tail.value(), tail_end, function, block_scope, targets);
				lowered_tail.storeResultInGivenPlace(
					MIRPlace(target_location),
					assign_hole,
					{ flagConstruct(target_location) },
					block_scope,
					{ expr.getPosition() }
				);
				return lowered_tail.begin;
			};

			auto lowered_body
			    = lowerCodeBlock(expr.block->body, lower_tail, function, block_scope, targets);
			valueOutput(lowered_body.begin, target_location);
		}

	private:
		static MIRValue unitTypeConstant() {
			return MIRValue{ MIRConstant{ tsh::ValueType<>::direct(tsh::getUnitType()) } };
		}

		/**
		 * @brief My idea behind this function is - if this needs to be lowered then this is
		 * comp-time context and the content of the type can't be determined. For example:
		 * ``` fun foo() = { var x: type = i64; var y = (x, i32); } ```
		 * So we just do a type construction per element dynamically, without assuming what the
		 * inner expression is.
		 */
		ExprLowerRes lowerAndLiftToType(const hc::Expr& expr, BlockBuilderRef continuation) {
			const auto value_type = expr.expression_type.getValueType();

			switch (value_type.getType().getKind()) {
			case tsh::Kind::Meta:
				return lowerSubExpr(expr, continuation);
			case tsh::Kind::Unit: {
				auto                        lowered    = lowerSubExpr(expr, continuation);
				[[maybe_unused]] const auto unit_value = lowered.getResult(function);
				return { lowered.begin, unitTypeConstant() };
			}
			case tsh::Kind::Tuple: {
				auto tuple_tmp = function.addTmp(value_type, expr_scope);
				auto result
				    = function.addTmp(tsh::ValueType<>::direct(tsh::getMetaType()), expr_scope);

				CORE_ASSERT(
					value_type.getRefKind() == tsh::ReferenceKind::Direct,
					"A lifted tuple is dereferenced by its coercion."
				);
				emitTupleLiftToType(MIRPlace(tuple_tmp), result, continuation);

				auto store_hole = continuation->addHole();
				auto lowered    = lowerSubExpr(expr, continuation);
				lowered.storeResultInGivenPlace(
					MIRPlace(tuple_tmp), store_hole, { flagConstruct(tuple_tmp) }, expr_scope, {}
				);
				return { lowered.begin, MIRValue{ result } };
			}
			default:
				CORE_PANIC("Only meta-types, units and tuples of those can be lifted.");
			}
		}

		/**
		 * @brief Adds to `block` the instructions lifting the tuple stored in `tuple_place` to a
		 * meta-type, written to `result`.
		 * @note Instructions are added from last to first, so the nested tuples are lifted after
		 * the `CreateTuple` instruction consuming them is added.
		 */
		void emitTupleLiftToType(
			const MIRPlace& tuple_place, MIRLocalRef result, BlockBuilderRef block
		) {
			auto& ctx       = function.getContext();
			auto  interface = tuple_place.type.getType().getInterface(ctx);

			std::vector<MIRValue>                         element_types;
			std::vector<std::pair<MIRPlace, MIRLocalRef>> nested_tuples;

			for (const auto& field: interface->getFieldsView()) {
				const auto field_place = tuple_place.withField(ctx, field.getSymbol());

				switch (field_place.type.getType().getKind()) {
				case tsh::Kind::Meta:
					element_types.emplace_back(field_place);
					break;
				case tsh::Kind::Unit:
					element_types.push_back(unitTypeConstant());
					break;
				case tsh::Kind::Tuple: {
					auto nested_result
					    = function.addTmp(tsh::ValueType<>::direct(tsh::getMetaType()), expr_scope);
					element_types.emplace_back(nested_result);
					nested_tuples.emplace_back(field_place, nested_result);
					break;
				}
				default:
					CORE_PANIC("Only meta-types, units and tuples of those can be lifted.");
				}
			}

			block->addInstruction(Instruction(
				Operation::MetaTypeOperation,
				MIRPlace(result),
				std::move(element_types),
				{ flagConstruct(result) },
				expr_scope,
				MetaParameters{ MetaKind::CreateTuple }
			));

			for (const auto& [nested_place, nested_result]: nested_tuples | std::views::reverse)
				emitTupleLiftToType(nested_place, nested_result, block);
		}

		static OperationWithParams builtinBinaryToOperation(const hc::BuiltinBinary builtin) {
			using enum hc::BuiltinBinary;
			switch (builtin) {
			/// Integer arithmetic ///
			case IntegerAdd:
				return { Operation::IntegerAdd };
			case IntegerSub:
				return { Operation::IntegerSub };
			case IntegerMul:
				return { Operation::IntegerMul };
			case IntegerDiv:
				return { Operation::IntegerDiv };
			case IntegerMod:
				return { Operation::IntegerMod };

			case IntegerBitAnd:
				return { Operation::IntegerBitAnd };
			case IntegerBitOr:
				return { Operation::IntegerBitOr };
			case IntegerBitXor:
				return { Operation::IntegerBitXor };
			case IntegerShl:
				return { Operation::IntegerShl };
			case IntegerShr:
				return { Operation::IntegerShr };
			/// Integer comparisons ///
			case IntegerLt:
				return { Operation::IntegerLt };
			case IntegerGt:
				return { Operation::IntegerGt };
			case IntegerLteq:
				return { Operation::IntegerLteq };
			case IntegerGteq:
				return { Operation::IntegerGteq };
			case IntegerEq:
				return { Operation::IntegerEq };
			case IntegerNeq:
				return { Operation::IntegerNeq };

			/// Floating point arithmetic ///
			case FloatAdd:
				return { Operation::FloatAdd };
			case FloatSub:
				return { Operation::FloatSub };
			case FloatMul:
				return { Operation::FloatMul };
			case FloatDiv:
				return { Operation::FloatDiv };

			/// Floating point comparisons ///
			case FloatLt:
				return { Operation::FloatLt };
			case FloatGt:
				return { Operation::FloatGt };
			case FloatLteq:
				return { Operation::FloatLteq };
			case FloatGteq:
				return { Operation::FloatGteq };
			case FloatEq:
				return { Operation::FloatEq };
			case FloatNeq:
				return { Operation::FloatNeq };

			case MetaEq:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::Eq } };
			case MetaNeq:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::Neq } };

			case BooleanAnd:
				return { Operation::BooleanAnd };
			case BooleanOr:
				return { Operation::BooleanOr };
			default:
				CORE_UNREACHABLE();
			}
		}

		static OperationWithParams builtinUnaryToOperation(const hc::BuiltinUnary builtin) {
			using enum hc::BuiltinUnary;
			switch (builtin) {
			case IntegerNegation:
				return { Operation::IntegerNeg };
			case IntegerBitNot:
				return { Operation::IntegerBitNot };
			case FloatNegation:
				return { Operation::FloatNeg };
			case BooleanNot:
				return { Operation::BooleanNot };
			case Box:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateBox } };
			case Ref:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateRef } };
			case RefMut:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateRefMut } };
			case Ptr:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreatePtr } };
			case PtrMut:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreatePtrMut } };
			case ManyPtr:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateManyPtr } };
			case ManyPtrMut:
				return { Operation::MetaTypeOperation,
				         MetaParameters{ MetaKind::CreateManyPtrMut } };
			case CPtr:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateCPtr } };
			case CPtrMut:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateCPtrMut } };
			case Slice:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateSlice } };
			case SliceMut:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::CreateSliceMut } };
			case SizeOf:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::SizeOf } };
			case AlignOf:
				return { Operation::MetaTypeOperation, MetaParameters{ MetaKind::AlignOf } };
			default:
				CORE_UNREACHABLE();
			}
		}

		/**
		 * Get the type of a MIR value.
		 * @param value A MIR value.
		 * @param ctx The query context for AbstractType generation.
		 * @return The type of the local value.
		 */
		static tsh::ValueType<> typeOfMIRValue(const MIRValue& value, query::Context& ctx) {
			variant_match(value.getVariant()) {
				variant_case(MIRConstant, constant) {
					return constant.value.getTypeOfStoredValue(ctx);
				}
				variant_case(MIRPlace, place) { return place.type; }
				variant_default { CORE_UNREACHABLE(); }
			}
			CORE_UNREACHABLE();
		}
	};

	ExprLowerRes lowerExpr(
		const hc::Expr&           expr,
		BlockBuilderRef           continuation,
		FunctionBuilder&          function,
		ScopeRef                  expr_scope,
		const ControlFlowTargets& targets
	) {
		ExprBlockVisitor visitor{ continuation, function, expr_scope, targets };
		expr.acceptVisitor(visitor);
		return visitor.out.value();
	}

	ExprLowerRes::ExprLowerRes(BlockBuilderRef begin, Storage value):
		  begin{ begin },
		  value{ std::move(value) } {}

	[[nodiscard]]
	tsh::ValueType<> ExprLowerRes::getResultType() {
		variant_match(value) {
			variant_case(MovedValue, moved) { return moved.owning_assign.type; }
			variant_case(Finalizer, res_data) { return res_data.type; }
			variant_default { CORE_PANIC("Function can be run only if MIRValue is not stored"); }
		}
		CORE_UNREACHABLE();
	}

	[[nodiscard]]
	base::Optional<MIRValue> ExprLowerRes::getResultIfStored() {
		variant_match(value) {
			variant_case(MIRValue, val) { return val; }
			variant_case_novalue(MovedValue) {
				// A moved value is stored, but handing the place out would drop the `Move` flag.
				return std::nullopt;
			}
			variant_case_novalue(Finalizer) { return std::nullopt; }
		}
		CORE_UNREACHABLE();
	}

	[[nodiscard]]
	MIRValue ExprLowerRes::getResult(FunctionBuilder& function) {
		auto finalize_and_get_result = [&](Finalizer& data) -> MIRValue {
			auto result = function.addTmp(data.type, data.instr.scope);
			data.instr.output.emplace(result);
			data.instr.flags.push_back(flagConstruct(result));
			data.hole.fill(data.instr);
			value = result;
			return result;
		};

		variant_match(value) {
			variant_case(MIRValue, val) { return val; }
			variant_case(MovedValue, moved) {
				// Nobody took the value over, so the temporary built below becomes its owner.
				return finalize_and_get_result(moved.owning_assign);
			}
			variant_case(Finalizer, res_data) { return finalize_and_get_result(res_data); }
		}
		CORE_UNREACHABLE();
	}

	[[nodiscard]]
	MIRValue ExprLowerRes::getResultAndTakeOwnership(
		FunctionBuilder& function, std::vector<OperationFlag>& flags
	) {
		variant_match(value) {
			variant_case(MovedValue, moved) {
				// The `Assign` the move produced only exists to give the `Move` flag an instruction
				// to sit on. The consumer carries the flag itself now, so the copy is not needed
				// and the value is read straight from its source place. Thus we Nop-out the `move`
				// assign.
				moved.owning_assign.hole.fillNop(moved.owning_assign.instr.scope);
				flags.push_back(flagMove(moved.source_local));

				const MIRValue source = moved.source;
				value                 = source;
				return source;
			}
			variant_case_novalue(MIRValue, Finalizer) {
				// A result that is not stored anywhere yet has to go through a temporary to be
				// passed on, and that temporary owns it.
				const bool     needs_temporary = getResultIfStored().empty();
				const MIRValue result          = getResult(function);
				if (needs_temporary)
					flags.push_back(flagMove(result.get<MIRPlace>().getBase<MIRLocalRef>()));

				return result;
			}
		}
		CORE_UNREACHABLE();
	}

	void ExprLowerRes::storeResultInGivenPlace(
		const MIRPlace&                   target,
		BlockBuilder::InstructionHole&    hole,
		const std::vector<OperationFlag>& flags,
		ScopeRef                          scope,
		InstructionMetadata               metadata
	) {
		auto fill_and_update = [&](Finalizer& data) {
			CORE_ASSERT(scope == data.instr.scope, "Scope mismatch!");

			hole.fillNop(scope);
			data.instr.output.emplace(target);
			data.instr.flags.insert(data.instr.flags.end(), flags.begin(), flags.end());
			// A store without a position (e.g. into the return value) must not erase the
			// position the instruction already has, or a call there has no line of its own.
			if (metadata.position.has_value()) data.instr.metadata = metadata;
			data.hole.fill(data.instr);
			value = target;
		};
		variant_match(value) {
			variant_case(MIRValue, val) {
				hole.fill(
					Instruction{ Operation::Assign, target, { val }, flags, scope, {}, metadata }
				);
			}
			variant_case(MovedValue, moved) {
				// The target becomes the owner of the value.
				fill_and_update(moved.owning_assign);
			}
			variant_case(Finalizer, res_data) { fill_and_update(res_data); }
		}
	}
}
