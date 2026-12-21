// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "packages.hpp"

#include <frontend/module_tree/functors.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>

#include <artifacts/artifacts.hpp>

namespace global_state {

	using compiler::frontend::packages::PackageInfo;

	namespace {
		std::vector<PackageInfo>                           packages;
		base::Optional<Box<artifacts::ArtifactCollection>> std_art_collection;
	}

	const std::vector<PackageInfo>& getPackages() { return packages; }

	base::Optional<base::Ref<artifacts::ArtifactCollection>> getStdArtifactsCollection() {
		return std_art_collection.map([](auto& box) { return box.refMut(); });
	}

	namespace {
		base::Optional<base::CRef<PackageInfo>> findPackage(base::StrID package_id) {
			for (const auto& pkg: packages)
				if (pkg.getPackageID() == package_id) return &pkg;
			return {};
		}
	}

	base::CRef<PackageInfo> getPackageInfo(
		const compiler::frontend::packages::PackageAccess& package
	) {
		if (auto package_ref = findPackage(package.getID())) return package_ref.value();
		CORE_PANIC("Package with ID ", package.getID(), " not found in global state!");
		CORE_UNREACHABLE();
	}

	compiler::frontend::packages::PackageLookupAccessLocked getPackageLookup(base::StrID package_id) {
		return { package_id, findPackage(package_id).has_value() };
	}

	namespace setters {
		void addPackage(const PackageInfo& package_info) { packages.push_back(package_info); }

		void addPackage(compiler::frontend::ModuleID root_module) {
			packages.emplace_back(
				root_module,
				compiler::frontend::getModuleRef(root_module)->getPackage().illegalAccess().getID(),
				base::StrID("not_supported"),
				std::vector<base::StrID>{},
				std::vector<compiler::frontend::packages::PackageDependencyInfo>{}
			);
		}

		void removePackage(compiler::frontend::ModuleID root_module) {
			std::erase_if(packages, [&](const PackageInfo& pkg) {
				return pkg.getRootModule().illegalAccess().getID() == root_module;
			});
		}

		void setCustomStdArtifactsCollection(
			base::Box<artifacts::ArtifactCollection> custom_art_collection
		) {
			CORE_ASSERT(std_art_collection.empty(), "custom std artifacts collection already set");
			std_art_collection = std::move(custom_art_collection);
		}
	}

}  // namespace global_state
