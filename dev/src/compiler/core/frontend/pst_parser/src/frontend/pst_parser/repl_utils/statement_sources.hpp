// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <base/collections/optional.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace query {
	struct Context;
}

namespace pst {
	class TopLevel;

	/**
	 * @brief Extracts the source text of each top-level statement of an already-parsed root.
	 *
	 * Iterates the root statements in parser-established order and slices the original source
	 * text using each statement's SourcePosition.
	 *
	 * @param ctx Active query context used to unlock the PST statement elements.
	 * @param root Parsed PST top-level element to extract statements from.
	 * @return One string per top-level statement, in source order.
	 */
	std::vector<std::string> extractStatementSources(query::Context& ctx, const TopLevel& root);

	/**
	 * @brief Parses @p contents as a script and splits it into the source text of each top-level
	 * statement, in source order.
	 *
	 * Works without a query context (the PST is accessed with illegalAccess), so it can be used
	 * outside of queries, e.g. while building a module tree.
	 *
	 * @param contents The script source text.
	 * @return The statement sources, or empty when the script has parse errors. The errors are
	 * not stored anywhere: they are only shown through dia::immediate_print_stream, when it is set.
	 */
	base::Optional<std::vector<std::string>> splitScriptIntoStatements(std::string_view contents);
}
