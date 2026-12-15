// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <frontend/module_tree/module_id.hpp>
#include <frontend/packages/packages.hpp>

#include <base/collections/optional.hpp>
#include <base/pointers/ref.hpp>

#include <artifacts/artifacts_fd.hpp>
#include <string_id/string_id.hpp>

#include <vector>

namespace global_state {

	/**
	 * @brief Returns the list of registered top-level packages.
	 * @warning Not for use inside queries: it registers no dependency, so a query reading it is
	 * not invalidated when packages are added, removed or changed. Inside queries use
	 * getPackageLookup or a PackageAccessLocked.
	 */
	const std::vector<compiler::frontend::packages::PackageInfo>& getPackages();

	/**
	 * @brief Returns the PackageInfo of an accessed package.
	 * Taking a PackageAccess means a query has to unlock a PackageAccessLocked first, which
	 * registers the dependency on that package; outside queries use its illegalAccess.
	 * @note Panics if no package with that id is registered.
	 */
	base::CRef<compiler::frontend::packages::PackageInfo> getPackageInfo(
		const compiler::frontend::packages::PackageAccess& package
	);

	/**
	 * @brief Looks up a package by its ID among the registered packages.
	 * Returns a result that has to be unlocked inside queries, so it can be safely used inside
	 * queries.
	 */
	compiler::frontend::packages::PackageLookupAccessLocked getPackageLookup(base::StrID package_id);

	/**
	 * @brief Returns the custom artifact collection used for the stdlib binaries, if one is set.
	 */
	base::Optional<base::Ref<artifacts::ArtifactCollection>> getStdArtifactsCollection();

	namespace setters {
		/** @brief Adds a package to the global state. */
		void addPackage(const compiler::frontend::packages::PackageInfo& package_info);

		/**
		 * @brief Adds a package with no dependencies (single-package convenience).
		 */
		void addPackage(compiler::frontend::ModuleID root_module);

		/** @brief Removes a package by its root module ID. */
		void removePackage(compiler::frontend::ModuleID root_module);

		/** @brief Sets the custom artifact collection for the stdlib binaries. */
		void setCustomStdArtifactsCollection(
			base::Box<artifacts::ArtifactCollection> custom_art_collection
		);
	}

}  // namespace global_state
