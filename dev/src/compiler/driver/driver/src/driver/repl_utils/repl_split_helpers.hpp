// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <frontend/module_tree/module_id.hpp>

#include <query_framework/context/context_fd.hpp>

#include <string>
#include <vector>

namespace compiler::repl {
	/**
	 * @brief Extract the source text of each top-level statement from a module.
	 *
	 * Iterates the TopLevel PST of the given module and slices the original source text
	 * using each statement's SourcePosition character range.
	 *
	 * Resolves module -> main file -> PST root, then delegates to pst::extractStatementSources.
	 *
	 * @param ctx Active query context used for module/PST queries.
	 * @param module_id Module whose main file top-level statements should be extracted.
	 * @return One string per top-level statement, in source order.
	 */
	std::vector<std::string> extractStatementSources(
		query::Context& ctx, frontend::ModuleID module_id
	);
}  // namespace compiler::repl
