// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "access.hpp"

#include <frontend/module_tree/access.hpp>
#include <frontend/module_tree/module_id.hpp>

#include <base/collections/optional.hpp>
#include <base/pointers/ref.hpp>

#include <filesystem/file_path.hpp>
#include <hashing/component_hash.hpp>
#include <query_framework/external/api.hpp>
#include <string_id/string_id.hpp>

#include <json/diagnostics.hpp>
#include <nlohmann/json_fwd.hpp>

#include <string_view>
#include <vector>

namespace compiler::frontend::packages {
	/**
	 * @brief Diagnostics for package parsing and resolution.
	 */
	using DiagnosticReporter = js::DiagnosticLogger;

	/**
	 * @brief Information about a package dependency in the package graph.
	 */
	struct PackageDependencyInfo final {
		/** @brief The ID of the dependency package. */
		base::StrID package_id;
		/**
		 * @brief Name used in importing code.
		 * Defaults to the dependency package's name when no explicit alias is set.
		 */
		base::StrID alias;
	};

	/**
	 * @brief Resolved information about a single package.
	 *
	 * Identified by its package id (== root module's package id). Provides access to its
	 * dependencies through a query-friendly mechanism: getPackageDependencyByAlias returns
	 * a PackageDependencyAliasAccessLocked whose unlock registers a side input recording the
	 * (package, alias) → target package lookup result.
	 */
	class PackageInfo final {
	public:
		PackageInfo(
			compiler::frontend::ModuleID       root_module,
			base::StrID                        name,
			base::StrID                        version,
			std::vector<base::StrID>           features,
			std::vector<PackageDependencyInfo> dependencies
		);

		/** @brief Package ID */
		[[nodiscard]] base::StrID getPackageID() const;

		/**
		 * @brief Package name — the default import name for this package.
		 * Unlock registers QueryPackageNameSideInput, so queries comparing against the name are
		 * invalidated when it changes; outside queries use illegalAccess.
		 */
		[[nodiscard]] PackageNameAccessLocked getName() const;

		/** @brief Stable hash of the package, used as side-input key. */
		[[nodiscard]] const hashing::ComponentHash::HashType& getPackageHash() const;

		/**
		 * @brief Root module of the package as an AccessLocked wrapper.
		 * Unlock in queries to register a dependency on the module; use illegalAccess outside.
		 */
		[[nodiscard]] compiler::frontend::ModuleAccessLocked getRootModule() const;

		/** @brief Version of the package (informational only — not tracked as a query input
		 * yet, see #2668). */
		[[nodiscard]] base::StrID getVersion() const;

		/** @brief Feature flags advertised by the package (informational only — not tracked as
		 * a query input yet, see #2668). */
		[[nodiscard]] base::CRef<std::vector<base::StrID>> getFeatures() const;

		/**
		 * @brief Direct dependencies declared by the package.
		 * Mirrors StandardModuleTreeNode::getSubmodules — on unlock registers
		 * QueryPackageDependencyCountSideInput so consumers depending on the dependency list
		 * are invalidated when its size changes; outside queries use illegalAccess.
		 */
		[[nodiscard]] PackageDependenciesAccessLocked getDependencies() const;

		/**
		 * @brief Lookup a dependency by its alias.
		 * Unlock registers QueryPackageDependencyAliasSideInput recording whether the alias
		 * exists and which package id it resolves to. Returns Optional<PackageAccessLocked>
		 * — empty if the alias is not declared. The caller decides whether to unlock further.
		 */
		[[nodiscard]] PackageDependencyAliasAccessLocked getPackageDependencyByAlias(base::StrID alias
		) const;

	private:
		friend class PackageAccessLocked;
		friend class PackageDependencyAccessLocked;
		friend class PackageDependencyAliasAccessLocked;

		/** @brief Compute the stable hash of a package from its package id. */
		[[nodiscard]] static hashing::ComponentHash::HashType computeHash(base::StrID package_id);

		compiler::frontend::ModuleID       m_root_module;
		base::StrID                        m_name;
		base::StrID                        m_version;
		std::vector<base::StrID>           m_features;
		std::vector<PackageDependencyInfo> m_dependencies;
		hashing::ComponentHash::HashType   m_hash;
	};

	/**
	 * @brief Describes a single external dependency parsed from manifest input.
	 */
	struct RawDependencyInfo final {
		/** @brief The id of the dependency package. Must match a package id in the manifest. */
		base::StrID package_id;

		/** @brief Alias of the dependency used in importing code. Empty if no explicit alias was
		 * provided (defaults to the dependency package's @c name). */
		base::Optional<base::StrID> alias;

		/**
		 * @brief Parse a dependency entry from JSON.
		 * @param report Reporter that receives any encountered diagnostics.
		 * @return The parsed dependency, or empty if a fatal error was reported.
		 */
		static base::Optional<RawDependencyInfo> fromJson(
			const nlohmann::json& json, const DiagnosticReporter& report
		);
	};

	/**
	 * @brief Describes a single package parsed from manifest input.
	 */
	struct RawPackageInfo final {
		/** @brief Unique identifier of the package. Referenced by dependencies and tasks. */
		base::StrID package_id;

		/** @brief Import name of the package. Used as the default alias when depending on this
		 * package without an explicit alias. */
		base::StrID package_name;

		/** @brief Version of the package. */
		base::StrID version;

		/** @brief File path to the package's source root. */
		fs::FilePath package_path;

		/** @brief Feature flags advertised by the package. */
		std::vector<base::StrID> features;

		/** @brief Direct dependencies declared by the package. */
		std::vector<RawDependencyInfo> dependencies;

		/**
		 * @brief Parse a package entry from JSON.
		 * @param report Reporter that receives any encountered diagnostics.
		 * @return The parsed package, or empty if a fatal error was reported.
		 */
		static base::Optional<RawPackageInfo> fromJson(
			const nlohmann::json& json, const DiagnosticReporter& report
		);
	};

	/**
	 * @brief Whether @p package_id is a valid package id: `[A-Za-z_][A-Za-z0-9_]*`.
	 * Package ids are a part of mangled symbol names, so they are restricted to identifier
	 * characters.
	 */
	[[nodiscard]] bool isValidPackageID(std::string_view package_id);

	/**
	 * @brief Make a valid package id out of an arbitrary string (e.g. a file name).
	 * Every character that is not allowed in a package id is replaced with '_', and '_' is
	 * prepended when the result would not start with a letter or '_'.
	 */
	[[nodiscard]] base::StrID sanitizePackageID(std::string_view raw);

	/**
	 * @brief Resolve a RawPackageInfo into a PackageInfo by loading its module tree.
	 * Pure — does not log; routes errors via @p report.
	 * @param all_packages Vector of all available package infos, used to resolve dependencies.
	 * @param override_root_module If given, used as the package's root module instead of loading
	 * the module tree from @p package_info's path.
	 * @return The loaded PackageInfo or empty if an error was reported.
	 */
	base::Optional<PackageInfo> createPackageInfo(
		const RawPackageInfo&                        package_info,
		const std::vector<RawPackageInfo>&           all_packages,
		const DiagnosticReporter&                    report,
		base::Optional<compiler::frontend::ModuleID> override_root_module = {}
	);

	/**
	 * @brief Drop dependencies that point to packages not declared in @p packages_info.
	 * Mutates each entry's @c dependencies in place.
	 * @p report errors for every dropped edge.
	 */
	void filterUndeclaredDependencies(
		std::vector<RawPackageInfo>& packages_info, const DiagnosticReporter& report
	);

	/**
	 * @brief Collect InputData for all package-related side inputs of @p packages.
	 *
	 * Produces QueryPackageSideInput and QueryPackageDependencyCountSideInput entries for every
	 * package, plus QueryPackageDependencyAliasSideInput entries re-created from stored
	 * metadata_PackageDependencyAliasLookup for lookups whose result is unchanged.
	 *
	 * @param from_previous_metadata If true, alias-lookup metadata is read from the previous
	 * compilation's nodes (driver init); otherwise from the current graph's nodes.
	 */
	void collectPackageInputData(
		const std::vector<PackageInfo>&          packages,
		bool                                     from_previous_metadata,
		std::vector<query::external::InputData>& out
	);

}  // namespace compiler::frontend::packages
