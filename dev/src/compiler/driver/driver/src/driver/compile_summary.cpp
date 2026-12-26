// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "compile_summary.hpp"

#include <printer/stream_printer.hpp>

namespace compiler::driver {

	int printCompileSummary(const int exit_code, std::ostream& out) {
		if (exit_code == 0)
			printer::StreamPrinter::printNL(
				{ "OK: compilation finished", printer::Color::Green }, out
			);
		else
			printer::StreamPrinter::printNL(
				{ "ERROR: compilation failed", printer::Color::Red }, out
			);
		return exit_code;
	}

}  // namespace compiler::driver
