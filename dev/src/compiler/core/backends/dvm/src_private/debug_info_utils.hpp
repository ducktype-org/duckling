// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <debug_info/debug_info.hpp>
#include <frontend/pst_parser/base_element/lang_parser_element.hpp>

#include <diagnostic/stable_position.hpp>

namespace compiler::backend_vm {
	/**
	 * @brief Maps the compiler stable position (dia::StablePosition) into a
	 * debug_info::SourcePosition with a PstHashPosition.
	 *
	 * Debug info is cached on disk together with the module and its positions are resolved later,
	 * so positions in macro expansions and baked templates are replaced with the source ones, see
	 * LangElement::getInputPosition.
	 */
	inline debug_info::SourcePosition mapDIPosition(const dia::StablePosition stable_pos) {
		const auto input_pos = pst::LangElement::getInputPosition(stable_pos);
		return { .line_col_position = debug_info::PstHashPostion{
					 .postion_scope_begin = input_pos.begin_node,
					 .postion_scope_end   = input_pos.end_node,
				 } };
	}
}
