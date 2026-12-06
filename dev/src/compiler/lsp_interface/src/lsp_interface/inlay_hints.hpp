// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <frontend/module_tree/source_file.hpp>

#include <base/pointers/ref.hpp>
#include <base/types/ints.hpp>

#include <diagnostic/source_position.hpp>

#include <string>
#include <vector>

namespace duck_ls {

	/**
	 * @brief A hint to show inside the code.
	 */
	struct Hint final {
		enum class Kind {
			Type,       ///< The type of a variable, shown right after its name: `x: i64`.
			Parameter,  ///< The name of a parameter, shown right before its argument: `f(a: 1)`.
		};

		Kind kind;
		/// The code the hint belongs to: a type hint goes right after it, a parameter hint
		/// right before it.
		dia::SourcePosition anchor;
		/// The text to show, like `: i64` or `a:`.
		std::string label;
	};

	/**
	 * @brief The inlay hints for the code between `first` and `last` in `file`.
	 *
	 * For now these are only type hints, for the variables declared without a type, like the
	 * `x` of `var x = 3i64;`, whose names are in the range.
	 *
	 * The PST is read with `illegalAccess`, which is safe here because it only picks what to
	 * ask HELIOS about, as in `getPstPath`.
	 *
	 * @param first The first code point of the range, as `toCodePointOffset` computes it.
	 * @param last The code point right after the range.
	 * @return The hints in the order of their places in the file. Empty when the file has parse
	 * errors, because HELIOS only runs on code that parses. A variable whose type HELIOS does
	 * not know gets no hint. A compiler failure that throws is logged and also gives no hints.
	 */
	std::vector<Hint> inlayHintsIn(
		base::Ref<compiler::frontend::SourceFile> file, usize first, usize last
	);
}
