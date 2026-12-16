// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <artifacts/artifacts.hpp>

namespace compiler::driver {

	/**
	 * @brief The file artifact `artifact_name` in the collection where the compiler saves its
	 * own debug artifacts, such as IR dumps - not the debug info of the compiled code, but
	 * insights into the compiler itself. Made if needed (see
	 * `artifacts::ArtifactCollection::fileArtifactAtOrNew`).
	 *
	 * @return The artifact, or a message describing why it cannot be made.
	 */
	[[nodiscard]] std::expected<artifacts::FileArtifact, std::string> getDebugArtifact(
		base::StrID artifact_name
	);
}
