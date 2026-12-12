// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <ser/ser.hpp>      // IWYU pragma: keep
#include <ser/std/all.hpp>  // IWYU pragma: keep
#include <ser/test.hpp>     // IWYU pragma: keep

namespace ser::duckling {

	/**
	 * @brief Anchor for the header-only library.
	 *
	 * The includes above make a plain build compile every ser header instead of leaving
	 * that to whichever test happens to include them. The symbol only keeps the static
	 * archive from being empty.
	 */
	extern const int MODULE_VERSION;

	const int MODULE_VERSION = ::ser::ConfigGlobal::FORMAT_VERSION;

}
