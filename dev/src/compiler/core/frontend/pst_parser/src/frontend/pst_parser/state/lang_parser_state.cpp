// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "lang_parser_state.hpp"

#include <atomic>

namespace pst {
	bool LangParserState::isSkipping() const { return skip_till_fallback; }

	void LangParserState::goUp() {
		CORE_ASSERT(
			fallback_stack.size() && std::holds_alternative<Fallback>(fallback_stack.back())
		        && std::get<Fallback>(fallback_stack.back()).type == SubStreamType::Recursive,
			"No recursive token stream to go up from"
		);
		auto& fallback = std::get<Fallback>(fallback_stack.back());
		checkAllParsed();
		current_stream  = std::move(fallback.saved_stream);
		current_context = std::move(fallback.saved_context);
		fallback_stack.pop_back();
		skip_till_fallback = false;
	}

	void LangParserState::goUpAndSkip() {
		CORE_ASSERT(
			fallback_stack.size() && std::holds_alternative<Fallback>(fallback_stack.back())
		        && std::get<Fallback>(fallback_stack.back()).type == SubStreamType::Recursive,
			"No recursive token stream to go up from"
		);
		auto& fallback = std::get<Fallback>(fallback_stack.back());
		checkAllParsed();
		u64 fwd         = fallback.post_jump;
		current_stream  = std::move(fallback.saved_stream);
		current_context = std::move(fallback.saved_context);
		fallback_stack.pop_back();
		tokens().skip(base::safeIntConv<i64>(fwd));
		skip_till_fallback = false;
	}

	void LangParserState::setSoftFallback(std::function<TokenStreamCondition> jump_on_error) {
		auto new_stream = ctokens().getSubstream(ctokens().size());
		fallback_stack.emplace_back(
			SoftFallback{ .saved_context = std::move(current_context),
			              .fail_jump     = std::move(jump_on_error) }
		);
		current_stream  = makeBox<TokenStream>(std::move(new_stream));
		current_context = std::get<SoftFallback>(fallback_stack.back()).saved_context.ref();
	}

	void LangParserState::setFallback(u64 length) {
		auto new_stream = ctokens().getSubstream(length);
		fallback_stack.emplace_back(
			Fallback{ .type          = NonRecursive,
			          .saved_stream  = std::move(current_stream),
			          .saved_context = std::move(current_context),
			          .post_jump     = length }
		);
		current_stream  = makeBox<TokenStream>(std::move(new_stream));
		current_context = std::get<Fallback>(fallback_stack.back()).saved_context.ref();
	}

	void LangParserState::exitFallback() {
		CORE_ASSERT(
			fallback_stack.size() && std::holds_alternative<Fallback>(fallback_stack.back())
		        && std::get<Fallback>(fallback_stack.back()).type == SubStreamType::NonRecursive,
			"No fallback token stream to go up from"
		);
		auto& fallback = std::get<Fallback>(fallback_stack.back());
		checkAllParsed();
		u64 fwd         = fallback.post_jump;
		current_stream  = std::move(fallback.saved_stream);
		current_context = std::move(fallback.saved_context);
		fallback_stack.pop_back();
		tokens().skip(base::safeIntConv<i64>(fwd));
		skip_till_fallback = false;
	}

	void LangParserState::exitSoftFallback() {
		CORE_ASSERT(
			fallback_stack.size() && std::holds_alternative<SoftFallback>(fallback_stack.back()),
			"No fallback token stream to go up from"
		);
		auto& fallback  = std::get<SoftFallback>(fallback_stack.back());
		auto  fun       = std::move(fallback.fail_jump);
		current_context = std::move(fallback.saved_context);
		fallback_stack.pop_back();
		if (isSkipping())
			while (!ctokens()[0].is(lexer::Token::Type::Sentinel) && !fun(ctokens(), 0))
				tokens().skip();
		skip_till_fallback = false;
	}

	void LangParserState::finalize() {
		finalized = true;
		checkAllParsed();
	}

	bool LangParserState::isFinalized() const { return finalized; }

	class NotAllParsedError;

	void LangParserState::checkAllParsed() {
		if (!isSkipping() && !empty()) {
			logInt(
				base::makeBox<NotAllParsedError>(dia::SourcePosition{
					getPosition(),
					ctokens()[base::safeIntConv<i64>(ctokens().size()) - 1].getPosition().getEnd() })
			);
		}
	}

	CRef<LangParserContext> LangParserState::getContext() const {
		return { dynamic_cast<const LangParserContext*>(current_context.get()) };
	}

	void LangParserState::copyOwnContext() {
		if (current_context.isRef()) current_context = current_context->copy();
	}

	void LangParserState::setContextClassName(base::StrID name) {
		if (name == getContext()->class_name) return;
		copyOwnContext();
		dynamic_cast<LangParserContext*>(&*current_context.getBox())->class_name = name;
	}

	void LangParserState::setContextBlockOrdering(BlockOrderType type) {
		if (type == getContext()->block_order) return;
		copyOwnContext();
		dynamic_cast<LangParserContext*>(&*current_context.getBox())->block_order = type;
	}

	void LangParserState::setContextStmt(StmtContext type) {
		if (type == getContext()->stmt_context) return;
		copyOwnContext();
		dynamic_cast<LangParserContext*>(&*current_context.getBox())->stmt_context = type;
	}

	void LangParserState::setContextUnlockGrouping(UnlockGrouping grouping) {
		if (grouping == getContext()->unlock_grouping) return;
		copyOwnContext();
		dynamic_cast<LangParserContext*>(&*current_context.getBox())->unlock_grouping = grouping;
	}

	void LangParserState::startUnlockGroup() {
		// The id only has to differ from ids of other scopes in the same tree. A global counter
		// keeps it unique also when trees parsed by different states are combined.
		static std::atomic<uint64_t> next_id = 1;
		setContextUnlockGrouping(
			{ .single_group_id = next_id.fetch_add(1, std::memory_order_relaxed) }
		);
	}

	void LangParserState::groupUnlockByElementType() {
		setContextUnlockGrouping(UnlockGrouping::byElementType());
	}

	BoxOrCRef<tpc::ParserContext> LangParserState::saveContext() {
		BoxOrCRef<tpc::ParserContext> saved = std::move(current_context);
		current_context                     = saved.ref();
		return saved;
	}

	void LangParserState::restoreContext(BoxOrCRef<tpc::ParserContext>&& saved) {
		current_context = std::move(saved);
	}

	class NotAllParsedError final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "error",
			         .family        = "parser",
			         .name          = "not_all_tokens_parsed_error" };
		}

	public:
		NotAllParsedError(dia::SourcePosition pos): dia::MessageWithCodeFragmentAndCause(pos) {}
	};

}
