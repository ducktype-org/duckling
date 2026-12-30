// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file queries.hpp
 * @brief This file contains top-level queries for interacting with HELIOS.
 * @note Other queries related to Symbols and Scopes can albo be called from outside HELIOS.
 */
#pragma once

#include <frontend/module_tree/module_id.hpp>
#include <helios/hout/hout.hpp>

#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>

namespace compiler::helios {
	// @FUTURE: perhaps we will need to add more granularity to HOUT generation for efficient
	// incremental compilation

	/**
	 * @brief Query FULL HOUTUnit of single module
	 *
	 * \parallel key helpers like isGlobalVar don’t modify globals
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryModuleHOUT,
		frontend::ModuleID,
		CRef<query::QResult<HOUTUnit>>,
		({
			// Compile module schedules other queries, so we don't want to interrupt it in the
			// middle of execution.
			// @TODO: #2496 maybe remove this tag.
			.catch_exceptions_if_using_qresult = false,
		})
	)

	/**
	 * @brief Query HOUTUnit of module and all its submodules recursively
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryModuleHOUTRecursively,
		frontend::ModuleID,
		query::QResult<std::vector<CRef<HOUTUnit>>>,
		({})
	)

	/**
	 * @brief Testing query: the HOUT of the functions, constants and global variables declared
	 * at the top level of the module's main file.
	 *
	 * Unlike `QueryModuleHOUT`, it skips nested scopes, class members, replicated symbols and the
	 * module-level checks. Prefer `QueryModuleHOUT`, the query the compilation uses. Use this one
	 * only when a test needs exactly the module's own top-level entities:
	 * - the module has a function that MIR rejects (e.g. tests of MIR errors). Collecting
	 *   replicated symbols lowers every function to MIR, so `QueryModuleHOUT` fails on it;
	 * - the test checks the HOUT of the module's own functions, and the generated functions
	 *   (constructors, replicated symbols) or the module-level checks would only get in its way.
	 *
	 * \parallel key helpers like isGlobalVar don’t modify globals
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QueryTopLevelEntities, frontend::ModuleID, CRef<query::QResult<HOUTUnit>>, ({}))

	// =================================== Utilities ===================================
	base::OkBad collectReplicatedSymbols(query::Context& ctx, HOUTUnit& out_unit);
}
