// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

/**
 * @file
 * @brief Every std adapter at once. They are separate headers because each one costs the
 * @details standard header it wraps, and separate includes are the whole reason they are
 * ser::Serializer<T> specializations rather than rules inside dispatch: <ser/ser.hpp>
 * serializes a type it has never heard of, and never pays for <map> to do it.
 *
 * Include this before the first ser::write or ser::read of a type that uses one of them.
 * A specialization has to be declared before the use that would instantiate the primary
 * template, which is the ordinary rule for any trait.
 */

#include <ser/std/map.hpp>
#include <ser/std/optional.hpp>
#include <ser/std/string.hpp>
#include <ser/std/tuple.hpp>
#include <ser/std/variant.hpp>
#include <ser/std/vector.hpp>
