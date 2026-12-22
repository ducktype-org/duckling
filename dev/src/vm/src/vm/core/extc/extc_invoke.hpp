// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <vm/core/extc/extc.hpp>
#include <vm/core/safe/exceptions.hpp>
#include <vm/core/thread/kill_process_exception.hpp>

namespace vm {
	/**
	 * @brief For VM implementations: runs `call`, a call of an external C function. Any exception
	 * it throws becomes an `ExtCError` given to `on_error`, whose result is returned instead. Only
	 * `KillProcessException` passes through.
	 */
	template<class CALL, class ON_ERROR>
	auto invokeExtCFunction(const CALL& call, const ON_ERROR& on_error) -> decltype(call()) {
		try {
			return call();
		} catch (const KillProcessException&) {
			throw;
		} catch (const exceptions::VMRuntimeException& error) {
			return on_error(ExtCError{ error.what() });
		} catch (const std::exception& error) {
			return on_error(ExtCError{ base::strConcat("C++ exception: ", error.what()) });
		} catch (...) { return on_error(ExtCError{ "unknown C++ exception" }); }
	}
}
