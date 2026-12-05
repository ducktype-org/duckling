// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

/**
 * @file
 * @brief Declarations of the two archives, for a header that only NAMES them - a pinned archive
 * type, a hook signature - and should not pull the archives in. Their default template
 * arguments live here, so every other declaration is consistent with this one.
 */

namespace ser {

	struct NoContext;

	template<class Ctx = NoContext>
	class In;

	template<class Buf, class Ctx = NoContext>
	class Out;

}  // namespace ser
