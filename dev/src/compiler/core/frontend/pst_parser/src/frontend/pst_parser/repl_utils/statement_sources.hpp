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
