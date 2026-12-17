// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/hout/elements/expr.hpp>
#include <mir/mir_structure/mir_lifetime_scope.hpp>
#include <mir/mir_structure/mir_local_ref.hpp>
#include <mir/mir_structure/mir_structure.hpp>

#include <base/collections/hashmap.hpp>
#include <base/collections/optional.hpp>
#include <base/pointers/ref.hpp>

#include <string_view>
#include <vector>

namespace compiler::mir {
	struct BlockBuilder;
	struct FunctionBuilder;

	// @TODO: since BlockBuilderRef can be a parameter
	// we will need to add BlockBuilderRef->BlockRef transformation
	// during building phase
	using BlockBuilderRef = Ref<BlockBuilder>;

	/**
	 * @brief Structure representing block in build process.
	 * @note It is a builder in the sense of design pattern.
	 */
	struct BlockBuilder final {
	private:
		BlockID id;

		/**
		 * @brief Debug-only name of the block, see @ref Block::debug_name.
		 */
		base::Optional<base::StrID> debug_name;

		/**
		 * @brief List of instructions kept in revered order.
		 * If given position does not have a value that means it is empty.
		 */
		std::vector<base::Optional<Instruction>> reversed_instruction;
		base::Optional<Instruction>              terminator;

	public:
		/**
		 * @brief Structure representing a hole in the block, that is
		 * empty instruction that has to be filled, before the block will be builded.
		 */
		struct InstructionHole final {
		private:
			BlockBuilderRef block_ref;
			usize           position;

			[[nodiscard]]
			bool isEmpty() const;

			InstructionHole(BlockBuilderRef block_ref, usize position);

		public:
			void fill(Instruction instruction);

			void fillNop(ScopeRef scope);

			friend struct BlockBuilder;
		};

		/**
		 * @brief Creates a builder of a block with the given index.
		 * @param vector_index index the block has in the function, it becomes its @ref BlockID.
		 * @param debug_name human readable name of the block, used only when printing the MIR.
		 * An empty name means the block stays unnamed.
		 */
		BlockBuilder(usize vector_index, std::string_view debug_name = {});

		[[nodiscard]]
		Block build() const;

		/**
		 * @brief Adds instruction to the block.
		 * @note Instructions are added from last to first
		 * @param instr
		 */
		void addInstruction(Instruction instr);

		/**
		 * @brief Adds instruction hole, that can be filled later.
		 * @note It is needed when one does not know the instruction he has to add, before something
		 * else will be lowered.
		 * @return InstructionHole
		 */
		InstructionHole addHole();

		void setTerminator(Instruction instruction);

		[[nodiscard]]
		BlockID getID() const;
	};

	/**
	 * @brief Structure representing function in build process.
	 * @note It is a builder in the sense of design pattern.
	 */
	struct FunctionBuilder final {
	private:
		base::Optional<base::StrID>                             name;
		base::StableVector<BlockBuilder>                        blocks;
		base::Optional<BlockBuilderRef>                         entry_block;
		base::StableVector<MIRLocal>                            local_list;
		base::HashMap<helios::code::HOUTExprID, MIRLocalMutRef> reusable_expr_locals;
		/// The locals visible by their HELIoS symbol, one frame per open lexical scope.
		std::vector<base::HashMap<helios::SymID, MIRLocalMutRef>> local_frames
		    = std::vector<base::HashMap<helios::SymID, MIRLocalMutRef>>(1);
		tsh::FunctionAbstractType function_type;

		/// Local id does not use global counter, since we want to keep the same id's
		/// in tests and in single run of the compiler (and in tests if global counter
		/// it would increment with each function compiler).
		u64 next_local_id{ 0 };

		LifetimeScopeTree lifetime_scope_tree;

		/**
		 * @brief Top level scope of the function.
		 * it is different from the root scope of litetime tree,
		 * since the root scope is the scope in which nothing
		 * should live.
		 * @important: This has to be defined below lifetime_scope_tree,
		 * since lifetime_scope_tree is used in its initialization.
		 */
		ScopeRef top_level_scope;

		/**
		 * @brief The scope that should be used for local variables
		 * that do not have a lifetime scope.
		 * @important: This has to be defined below lifetime_scope_tree,
		 * since lifetime_scope_tree is used in its initialization.
		 */
		ScopeRef no_lifetime_scope;

		query::Context& ctx;

		/**
		 * HELIOS SymID related to the function.
		 * Functions without a helios_id are functions created for eg. from expressions
		 */
		using HSymID = std::variant<FunctionSymID, GlobalVariableCtorDtor>;
		HSymID helios_symbol;

		/** @brief Makes `local` visible by its HELIoS symbol in the innermost local frame. */
		MIRLocalMutRef makeVisible(MIRLocalMutRef local);

	public:
		/**
		 * @brief Keeps a frame of locals open while it lives; the locals added meanwhile are
		 * visible to `findLocal` only until it is destroyed.
		 */
		class [[nodiscard]] LocalFrame final {
			FunctionBuilder& function;

		public:
			explicit LocalFrame(FunctionBuilder& function);
			~LocalFrame();

			LocalFrame(const LocalFrame&)            = delete;
			LocalFrame& operator=(const LocalFrame&) = delete;
		};

		FunctionBuilder(query::Context& ctx, const HSymID helios_symbol);

		FunctionBuilder(
			query::Context& ctx, const HSymID helios_symbol, tsh::FunctionAbstractType function_type
		);

		[[nodiscard]]
		Function build();

		void setName(base::StrID name);

		/**
		 * Adds a local variable to MIR function, from helios_id representing it, and makes it
		 * visible in the innermost local frame.
		 */
		MIRLocalMutRef addLocal(helios::SymID helios_id);

		/**
		 * Adds a local parameter variable to MIR function from helios_id representing it, and
		 * makes it visible in the innermost local frame.
		 */
		MIRLocalMutRef addParameter(helios::SymID helios_id, u64 parameter_index);

		/**
		 * @brief Opens a frame for the locals of a new lexical scope.
		 *
		 * Each lowered copy of a declaration gets a local of its own: the same HOUT declaration
		 * can appear more than once in a function, e.g. a default argument is copied into
		 * every call.
		 */
		LocalFrame openLocalFrame();

		/**
		 * Creates a temporary local value, identified by the reusable HOUT expression it
		 * represents. Also sets its lifetime scope.
		 * @note: If the temporary value for the given expression already exists, it will be
		 * returned instead of creating a new one.
		 */
		[[nodiscard]]
		MIRLocalMutRef getTmpForReusableExpr(
			const helios::code::ReusableExpr& reusable_expr, ScopeRef scope
		);

		/**
		 * Creates an anonymous temporary local value.
		 * Also sets its lifetime scope.
		 */
		[[nodiscard]]
		MIRLocalMutRef addTmp(tsh::ValueType<> type, ScopeRef scope);

		/**
		 * Creates an anonymous temporary local value.
		 * It sets the proper special meaning to the local variable
		 * and proper local lifetime flags. The return value place
		 * should not have destructors nor scope flags.
		 */
		[[nodiscard]]
		MIRLocalMutRef addReturnTmp(tsh::ValueType<> type);

		/**
		 * Add a temporary local value of type bool
		 * as a condition result temporary. It is used to store the result
		 * of conditions in ifs and loops, so that the condition value can
		 * be destructed properly and this local will not be destructed, as
		 * it is needed in the branching instruction.
		 */
		[[nodiscard]]
		MIRLocalMutRef addConditionTmp(ScopeRef scope);

		/**
		 * Finds the local variable visible in the open local frames, innermost first. Does not
		 * check the global scope.
		 * @param helios_id The HELIoS symbol ID of the local variable.
		 * @return The local variable reference, if found.
		 */
		[[nodiscard]]
		base::Optional<MIRLocalMutRef> findLocal(const helios::SymID helios_id) const;

		/** @brief Like `findLocal`, but the local must be visible. */
		[[nodiscard]]
		MIRLocalMutRef getLocal(const helios::SymID helios_id) const;

		/**
		 * @brief Adds a new empty block to the function.
		 * @param debug_name human readable name telling what the block is generated for
		 * (for example `if.then`). It is only used when printing the MIR, so an empty name is
		 * fine, but naming the block makes the printed MIR much easier to follow.
		 */
		[[nodiscard]]
		BlockBuilderRef newBlock(std::string_view debug_name = {});

		void setEntry(BlockBuilderRef block);

		[[nodiscard]]
		ScopeRef getTopLevelScope() const;

		[[nodiscard]]
		ScopeRef getNoLifetimeScope() const;

		[[nodiscard]]
		ScopeRef newScope(ScopeRef parent);

		[[nodiscard]]
		query::Context& getContext();

		[[nodiscard]]
		tsh::ValueType<> getResultType() const;

		/**
		 * This is needed only for some assertins.
		 */
		[[nodiscard]]
		HSymID getHeliosSymbol() const;
	};
}
