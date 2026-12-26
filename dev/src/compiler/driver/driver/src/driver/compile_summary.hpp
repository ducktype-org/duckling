// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <iostream>
#include <utility>

namespace compiler::driver {
	/**
	 * @brief Print the one-line summary that ends every compile command.
	 *
	 * Prints a green `OK: compilation finished` when `exit_code` is 0, and a red
	 * `ERROR: compilation failed` for any other exit code.
	 *
	 * @param exit_code The exit code the compile command is about to return.
	 * @param out The stream to print to (stderr by default, next to the diagnostics).
	 * @return `exit_code`, unchanged.
	 */
	int printCompileSummary(int exit_code, std::ostream& out = std::cerr);

	/**
	 * @brief Wrap a compile command handler so that it ends with the summary line.
	 *
	 * The returned handler forwards its arguments to `handler`, prints the summary for the exit
	 * code `handler` returned (see `printCompileSummary`) and returns that exit code unchanged.
	 * An exception thrown by `handler` propagates and no summary is printed.
	 *
	 * @param handler A callable returning the command's exit code.
	 * @param out The stream the summary is printed to.
	 * @return The wrapped handler.
	 */
	template<typename Handler>
	auto withCompileSummary(Handler handler, std::ostream& out = std::cerr) {
		return [handler = std::move(handler), &out](const auto&... args) -> int {
			return printCompileSummary(handler(args...), out);
		};
	}
}
