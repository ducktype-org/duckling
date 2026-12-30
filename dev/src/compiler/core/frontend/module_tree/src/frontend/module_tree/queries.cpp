// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "queries.hpp"

#include "functors.hpp"
#include "module_tree.hpp"

#include <frontend/module_tree/access.hpp>
#include <global_state/packages.hpp>

#include <base/collections/optional.hpp>
#include <base/str/str_utils.hpp>
#include <base/types/bit256.hpp>
#include <base/types/ints.hpp>

#include <query_framework/context/context.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <string_id/string_id.hpp>

namespace compiler::frontend {

	base::Optional<ModuleID> getRelativeModule(
		query::Context& ctx, ModuleID from, const std::vector<base::StrID>& path
	) {
		CORE_ASSERT(path.size() >= 1, "Empty module path");

		// @TODO: ambiguities

		// first step (in priority):
		// * check children
		// * check ancestors
		// * check package dependencies

		auto from_module_ref = getModuleRef(from);

		base::Optional<ModuleID> current_module = from_module_ref->findSubmodule(ctx, path.at(0));

		if (not current_module.has_value()) {
			base::Optional<ModuleID> ancestor = ctx.query<QueryParentModule>(from);
			while (ancestor) {
				if (frontend::moduleName(ancestor.value()) == path.at(0)) {
					current_module = ancestor.value();
					break;
				}
				ancestor = ctx.query<QueryParentModule>(ancestor.value());
			}
		}

		if (not current_module.has_value()) {
			// Look up the dependency by alias in the current module's package.
			// Uses getPackageDependencyByAlias so we register a dependency only on this specific
			// (package, alias) edge instead of on every dependency of the package.
			auto owner_pkg_id     = from_module_ref->getPackage().unlock(ctx).getID();
			auto owner_locked_opt = global_state::getPackageLookup(owner_pkg_id).unlock(ctx);
			// The only situation where the owner package is not registered is in the tests.
			if (not owner_locked_opt.has_value()) return {};
			auto owner_pkg = global_state::getPackageInfo(owner_locked_opt.value().unlock(ctx));

			if (owner_pkg->getName().unlock(ctx) == path.at(0)) {
				current_module = owner_pkg->getRootModule().unlock(ctx).getID();
			} else {
				auto dep_locked_opt
				    = owner_pkg->getPackageDependencyByAlias(path.at(0)).unlock(ctx);
				if_opt_some(dep_locked_opt, dep_locked) {
					auto dep_package_info = global_state::getPackageInfo(dep_locked.unlock(ctx));
					current_module        = dep_package_info->getRootModule().unlock(ctx).getID();
				}
			}
		}

		// second step: follow submodules
		for (usize i = 1; i < path.size() and current_module.has_value(); i++)
			current_module = getModuleRef(current_module.value())->findSubmodule(ctx, path.at(i));

		return current_module;
	}

	base::Optional<ModuleID> getModuleByAbsolutePath(
		query::Context& ctx, base::StrID package_id, const std::vector<base::StrID>& path
	) {
		auto package_locked = global_state::getPackageLookup(package_id).unlock(ctx);
		if_opt_none(package_locked) return {};

		auto package_info   = global_state::getPackageInfo(package_locked.value().unlock(ctx));
		auto current_module = package_info->getRootModule().unlock(ctx).getID();

		// follow submodules
		for (const auto& component: path) {
			auto maybe_child = getModuleRef(current_module)->findSubmodule(ctx, component);
			if (not maybe_child.has_value()) return {};
			current_module = maybe_child.value();
		}

		return current_module;
	}
}
