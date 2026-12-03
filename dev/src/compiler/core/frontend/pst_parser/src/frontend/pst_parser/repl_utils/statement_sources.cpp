// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "statement_sources.hpp"

#include "../elements/hierarchy/declarations/top_level.hpp"
#include "../pst/parsed_pst.hpp"

namespace pst {
	namespace {
		/**
		 * @brief The source text covered by @p pos (both ends included).
		 */
		std::string sourceTextAt(const dia::SourcePosition& pos) {
			return pos.getSource()->getCharRange(pos.getStart(), pos.getEnd() + 1).stdString();
		}
	}

	std::vector<std::string> extractStatementSources(query::Context& ctx, const TopLevel& root) {
		std::vector<std::string> sources;
		for (auto stmt_locked: root.getStatements()) {
			auto stmt = stmt_locked.unlock(ctx);
			sources.emplace_back(sourceTextAt(stmt->getSourcePosition().unlock(ctx)));
		}
		return sources;
	}

	base::Optional<std::vector<std::string>> splitScriptIntoStatements(std::string_view contents) {
		auto parsed = ParsedPST<>::fromContents(contents, PSTType::Script);
		if (parsed->getLogger()->bad()) return {};

		auto root = parsed->getRootElement().illegalAccess();
		if (!root.has_value()) return {};

		std::vector<std::string> sources;
		for (auto stmt_locked: root.value()->getStatements()) {
			auto stmt = stmt_locked.illegalAccess();
			if (!stmt.has_value()) return {};
			sources.emplace_back(sourceTextAt(stmt.value()->getSourcePosition().illegalAccess()));
		}
		return sources;
	}
}
