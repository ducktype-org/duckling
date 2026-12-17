// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <cstdint>

/**
 * @file
 * @brief ser::Options alone, for a header that only declares how its stream is framed - a
 * constant like `inline constexpr ser::Options MY_STREAM{ ... }` - without pulling in the
 * read and write entry points.
 */

namespace ser {

	/**
	 * @brief options
	 * @details What goes around the payload. The envelope is described in stream/header.hpp; this
	 * is the switch that puts one there.
	 *
	 * header DEFAULTS TO FALSE: without it a stream loses version, platform and schema
	 * validation and nothing else, and ser::write then produces exactly the payload - which
	 * is what makes the format testable byte for byte.
	 *
	 * user_magic brands the stream as yours: four bytes after "SER\0" that a reader passes
	 * back in, so somebody else's ser stream is BadMagic rather than reaching your schema
	 * check. There is no checksum flag, because payload_crc is written as 0 and a flag that
	 * quietly does nothing is worse than an absent one.
	 */
	struct Options final {
		bool            header     = false;
		::std::uint32_t user_magic = 0;
	};

}  // namespace ser
