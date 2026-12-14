// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

namespace compiler::tsh {
	/**
	 * @brief What the language allows to do with values of a type, e.g. whether they can be
	 * copied. Computed by `QueryTypeProperties`, see `tsh/queries/type_properties.hpp`.
	 *
	 * A new property is added here, in `neutralProperties` and in `addPart`, and then wherever the
	 * walk of `QueryTypeProperties` has a rule for it.
	 *
	 * The walk of `QueryTypeProperties` handles classes which hold themselves, e.g. through a
	 * `box`, and it relies on every property following two rules:
	 * - A property of a type is decided only by the same property of the types it holds, never by
	 *   another property.
	 * - The parts are combined with `addPart`, and a rule of the walk may only replace the result
	 *   with a fixed value, e.g. "a class with a user-defined copy constructor is copyable".
	 * A property which breaks them, e.g. one which holds when a part does *not* have some
	 * property, needs the walk to be rethought.
	 */
	struct TypeProperties {
		/**
		 * @brief Whether destroying a value does nothing, so no destructor has to be called.
		 * Importantly, it is used in LIR lowering to determine if destructor calls and lifetime
		 * flags are needed.
		 */
		bool is_trivially_destructible;
		/**
		 * @brief Whether a value can be created without being given any, like `i32` or a class
		 * whose fields can be.
		 */
		bool is_default_constructible;
		/**
		 * @brief Whether a value can be created by filling its memory with zeros, with no
		 * generated default constructor. For example `class U { b: i64; }` can, while
		 * `class T { a: i64 = 1; }` cannot.
		 */
		bool is_trivially_zero_initializable;
		/**
		 * @brief Whether a value can be copied.
		 */
		bool is_copyable;
		/**
		 * @brief Whether a value can be copied by just copying its bytes.
		 */
		bool is_trivially_copyable;
		/**
		 * @brief Whether a value carries any information, in an information-theoretic sense. For
		 * example `()` does not, while `((), i32)` and `(ref (), ())` do.
		 */
		bool carries_information;

		/**
		 * @brief The properties of a type which holds nothing, like an empty class. Adding them to
		 * other properties with `addPart` changes nothing.
		 * @note These are also used as *assumed properties* of a class which lies on a cycle,
		 * until that cycle is resolved.
		 */
		static constexpr TypeProperties neutralProperties() {
			return {
				.is_trivially_destructible       = true,
				.is_default_constructible        = true,
				.is_trivially_zero_initializable = true,
				.is_copyable                     = true,
				.is_trivially_copyable           = true,
				.carries_information             = false,
			};
		}

		/**
		 * @brief Adds the properties of a part, e.g. a field, to the properties of the type which
		 * holds it. The type carries information when any of its parts does, and has every other
		 * property when all of its parts have it.
		 */
		constexpr void addPart(const TypeProperties& part) {
			is_trivially_destructible
			    = is_trivially_destructible and part.is_trivially_destructible;
			is_default_constructible = is_default_constructible and part.is_default_constructible;
			is_trivially_zero_initializable
			    = is_trivially_zero_initializable and part.is_trivially_zero_initializable;
			is_copyable           = is_copyable and part.is_copyable;
			is_trivially_copyable = is_trivially_copyable and part.is_trivially_copyable;
			carries_information   = carries_information or part.carries_information;
		}

		bool operator==(const TypeProperties&) const = default;
	};
}
