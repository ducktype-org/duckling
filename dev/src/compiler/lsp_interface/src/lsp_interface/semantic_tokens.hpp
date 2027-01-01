// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file semantic_tokens.hpp
 * @brief Classification of the tokens of a source file for the `textDocument/semanticTokens`
 * requests.
 */

#pragma once

#include <frontend/module_tree/source_file.hpp>
#include <lsp/types.h>

#include <base/pointers/ref.hpp>

#include <query_framework/context/context_fd.hpp>

namespace duck_ls {

	/**
	 * @brief The legend the server advertises: the token types and modifiers in the order the
	 * indices of `lsp::SemanticTokenTypes` and `lsp::SemanticTokenModifiers` refer to.
	 *
	 * Only `declaration` and `readonly` are ever set; the rest are listed so that a modifier's bit
	 * is always its index in the generated enum.
	 */
	lsp::SemanticTokensLegend semanticTokensLegend();

	/**
	 * @brief Classifies the names of `file` and encodes them the way the protocol expects:
	 * sorted and relative to the previous token.
	 *
	 * Names are classified by their declarations and the semantic analysis of the expressions
	 * they appear in, which is only safe once the whole package parsed: without `analyze` the
	 * result is empty. Everything else (keywords, literals, operators, comments and the names
	 * the analysis could not classify) is left to the client's syntax grammar.
	 */
	lsp::SemanticTokens collectSemanticTokens(
		query::Context& ctx, base::Ref<compiler::frontend::SourceFile> file, bool analyze
	);
}
