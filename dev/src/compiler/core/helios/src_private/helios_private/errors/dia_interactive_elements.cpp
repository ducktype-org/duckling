// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "dia_interactive_elements.hpp"

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/method.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/function.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/function_decl.hpp>
#include <frontend/pst_parser/elements/hierarchy/expressions/identifier_literal.hpp>
#include <frontend/pst_parser/elements/hierarchy/lists/selector_list.hpp>
#include <helios_private/scopes/scopes.hpp>
#include <helios_private/symbols/symbol_data.hpp>

#include <base/collections/hashmap.hpp>

#include <diagnostic/core/diagnostic_arguments.hpp>
#include <diagnostic/placeholder.hpp>
#include <diagnostic/source_position.hpp>
#include <query_framework/context/context.hpp>
#include <query_framework/entry/with_context_do.hpp>

namespace compiler::helios {
	using namespace dia;

	class IsAliasNote: public MessageBase {
		Metadata getMetadata() const final {
			return {
				.template_type = "message", .type = "note", .family = "lookup", .name = "is_alias"
			};
		}

	public:
		IsAliasNote(std::string alias_name, std::string underlying_name): MessageBase() {
			addArgument<TextArgument>("alias_name", std::move(alias_name));
			addArgument<TextArgument>("underlying_name", std::move(underlying_name));
		}
	};

	namespace {
		/**
		 * @brief Get source position from a PST element of a function-like character
		 * (pst of a function, function declaration or class method). The position spans only
		 * the name and the parameters, e.g. `a(x: i32)` in `fun a(x: i32) -> i32 = 0;`.
		 */
		dia::StablePosition getFunctionLikeSourcePosition(
			query::Context& ctx, pst::Access<pst::LangElement> function_like
		) {
			auto name_and_params = [&ctx](const auto& function) {
				auto name_pos = function->getName().unlockIfLocked(ctx)->getStablePosition();
				return name_pos.extendedWithSubsequentPos(
					function->getParams().unlockIfLocked(ctx)->getStablePosition()
				);
			};

			switch (function_like->getElementKind()) {
			case pst::ElementKind::Fun:
				return name_and_params(function_like.dynamicCast<pst::Fun>().value());
			case pst::ElementKind::FunDecl:
				return name_and_params(function_like.dynamicCast<pst::FunDecl>().value());
			case pst::ElementKind::ClassMethod:
				return name_and_params(function_like.dynamicCast<pst::Method>().value());
			default:
				CORE_PANIC(
					"Expected a function, function-like or a method expected while getting "
					"function "
					"source position."
				);
			}
		}
	}

	InteractiveType::InteractiveType(
		query::Context&                               ctx,
		tsh::ValueType<>                              value_type,
		base::Optional<pst::Access<pst::LangElement>> pst_expr
	):
		  value_type(value_type),
		  pst_expr(std::move(pst_expr)) {
		if (pst_expr.has_value()) {
			this->displayed_name
			    = pst_expr.value()
			          ->getSourcePosition()
			          .illegalAccess()
			          .content();  // Here we should use illegalAccess, maybe serialize the PST
		} else
			this->displayed_name = value_type.sourceTypeName(ctx);
	}

	Box<dia_args::Component> InteractiveType::getValue(MessageBase& msg) {
		// In the future, we should divide this method into two methods,
		// first to add the linked messages,
		// second to create the link component.

		std::vector<std::string> linked_messages_ids;
		for (auto& [id, linked_msg]: this->linked_messages) {
			msg.addLinkedMessage(id, std::move(linked_msg));
			linked_messages_ids.push_back(id);
		}

		msg.addEntity<TextBasedEntity>(linked_messages_ids, this->displayed_name);
		auto content = makeBox<dia_args::TextComponent>(this->displayed_name);
		auto link
		    = makeBox<dia_args::LinkComponent>(std::move(linked_messages_ids), std::move(content));
		return link;
	}

	class FunctionDeclaredHereNote final: public dia::MessageWithCodeFragmentAndCause {
		dia::Metadata getMetadata() const final {
			return { .template_type = "message",
			         .type          = "note",
			         .family        = "type_check",
			         .name          = "function_declared_here" };
		}

	public:
		FunctionDeclaredHereNote(dia::StablePosition source_position):
			  MessageWithCodeFragmentAndCause(source_position) {}
	};

	InteractiveFunction::InteractiveFunction(
		query::Context&                               ctx,
		SymID                                         function_symbol,
		base::Optional<pst::Access<pst::LangElement>> pst_expr
	):
		  function_symbol(function_symbol),
		  pst_expr(std::move(pst_expr)) {
		if (getSymRef(function_symbol)->isPstImplemented()) {
			auto position = getFunctionLikeSourcePosition(
				ctx, getSymRef(function_symbol)->maybePstElement().value().unlock(ctx)
			);
			auto id = MessageBase::getUniqueID();
			this->linked_messages.put(std::move(id), makeBox<FunctionDeclaredHereNote>(position));
		}
		this->displayed_name = name(function_symbol).str();
	}

	Box<dia_args::Component> InteractiveFunction::getValue(MessageBase& msg) {
		std::vector<std::string> linked_messages_ids;
		for (auto& [id, linked_msg]: this->linked_messages) {
			msg.addAttachedMessage(id, std::move(linked_msg));
			linked_messages_ids.push_back(id);
		}

		msg.addEntity<TextBasedEntity>(linked_messages_ids, this->displayed_name);

		auto content = makeBox<dia_args::TextComponent>(this->displayed_name);
		auto link
		    = makeBox<dia_args::LinkComponent>(std::move(linked_messages_ids), std::move(content));
		return link;
	}

}
