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
