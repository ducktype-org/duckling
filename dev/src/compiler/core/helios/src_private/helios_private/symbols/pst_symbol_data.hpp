// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <frontend/pst_parser/access/access_pst.hpp>
#include <frontend/pst_parser/base_element/lang_parser_element.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/patterns/flow_pattern.hpp>
#include <helios/attributes/builtins.hpp>
#include <helios/scope_id.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/types.hpp>

namespace compiler::helios {
	/**
	 * @brief Symbol data for all symbols that are created from PST elements.
	 */
	struct PstImplementedSemantics final {
		/**
		 * Scope in which the symbol was defined.
		 */
		ScopeID scope;

		/**
		 * Hash of the PST element that the symbol was created from.
		 */
		pst::HashType pst_element_hash;

		PstImplementedSemantics(ScopeID scope, pst::HashType pst_element_hash):
			  scope(scope),
			  pst_element_hash(pst_element_hash) {}

		/**
		 * Return associated pst_element.
		 */
		[[nodiscard]] pst::AccessLocked<pst::LangElement> getElement() const {
			return pst::LangElement::getByStableHash(pst_element_hash);
		}
	};

	/**
	 * @brief Symbol data for symbols declared in a match pattern.
	 */
	struct PatternSemantics final {
		/**
		 * Scope in which the symbol was defined.
		 */
		ScopeID scope;

		/**
		 * Hash of the PST element that the symbol was created from.
		 */
		pst::HashType pst_element_hash;

		/**
		 * Hash of the PST flow pattern element that the symbol was created from.
		 */
		// @TODO: #1924 Adjust as needed for more complex patterns, especially for nested patterns.
		pst::HashType flow_pattern_hash;

		PatternSemantics(
			ScopeID scope, pst::HashType pst_element_hash, pst::HashType flow_pattern_hash
		):
			  scope(scope),
			  pst_element_hash(pst_element_hash),
			  flow_pattern_hash(flow_pattern_hash) {}

		/**
		 * Return associated pst_element.
		 */
		[[nodiscard]] pst::AccessLocked<pst::LangElement> getElement() const {
			return pst::LangElement::getByStableHash(pst_element_hash);
		}

		/**
		 * Return a flow pattern that introduces the symbol.
		 */
		[[nodiscard]] pst::Access<pst::FlowPattern> getFlowPattern(query::Context& ctx) const {
			auto flow_opt = pst::LangElement::getByStableHash(flow_pattern_hash)
			                    .unlock(ctx)
			                    .dynamicCast<pst::FlowPattern>();
			if (!flow_opt.has_value()) {
				ctx.log<dia::NotYetImplementedCodeError>(
					"Pattern symbol introduced outside of a flow pattern.",
					getElement().unlock(ctx)->getStablePosition()
				);
			}
			return flow_opt.value();
		}
	};

	/**
	 * @brief Symbol data for symbols declared in a class body, i.e. fields, methods,
	 * constructors and destructors.
	 */
	struct ClassMemberSemantics final {
		/**
		 * Scope in which the symbol was defined.
		 */
		ScopeID scope;

		/**
		 * Hash of the PST element that the symbol was created from.
		 */
		pst::HashType pst_element_hash;

		/**
		 * Class the symbol is a member of.
		 */
		tsh::ClassAbstractType owner_class;

		ClassMemberSemantics(
			ScopeID scope, pst::HashType pst_element_hash, tsh::ClassAbstractType owner_class
		):
			  scope(scope),
			  pst_element_hash(pst_element_hash),
			  owner_class(owner_class) {}

		/**
		 * Return associated pst_element.
		 */
		[[nodiscard]] pst::AccessLocked<pst::LangElement> getElement() const {
			return pst::LangElement::getByStableHash(pst_element_hash);
		}
	};

	/**
	 * @brief Symbol data for compiler builtins, i.e. PST `fundecl`s carrying a `@builtin("...")`
	 * attribute. The declaration comes from the PST, but the implementation is provided by the
	 * compiler (see `getBuiltinImpl`) rather than from a body in the source.
	 */
	struct BuiltinSemantics final {
		/**
		 * Scope in which the symbol was defined.
		 */
		ScopeID scope;

		/**
		 * Hash of the PST element that the symbol was created from.
		 */
		pst::HashType pst_element_hash;

		/**
		 * Which builtin this symbol implements.
		 */
		BuiltinKind builtin;

		BuiltinSemantics(ScopeID scope, pst::HashType pst_element_hash, BuiltinKind builtin):
			  scope(scope),
			  pst_element_hash(pst_element_hash),
			  builtin(builtin) {}

		/**
		 * Return associated pst_element.
		 */
		[[nodiscard]] pst::AccessLocked<pst::LangElement> getElement() const {
			return pst::LangElement::getByStableHash(pst_element_hash);
		}
	};
}
