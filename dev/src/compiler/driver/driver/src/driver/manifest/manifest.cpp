// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "manifest.hpp"

#include <frontend/packages/packages.hpp>

#include <base/str/str_utils.hpp>

#include <json/diagnostics.hpp>
#include <nlohmann/json.hpp>

#include <unordered_set>
#include <utility>

namespace compiler::driver {

	namespace fp = compiler::frontend::packages;

	base::Optional<PackageCompilationManifest> PackageCompilationManifest::fromJson(
		const nlohmann::json& json, const manifest::DiagnosticReporter& report
	) {
		if (!js::checkIsObject(json, "manifest", report)) return {};

		js::checkForUnknownFields(json, { "packages", "tasks" }, {}, "manifest", report);

		auto packages_array
		    = js::getArray(json, "packages", "Manifest requires a packages array!", report);
		if (!packages_array) return {};

		bool                            had_fatal = false;
		std::vector<fp::RawPackageInfo> packages;
		packages.reserve(packages_array->size());
		for (const auto& pkg_json: *packages_array) {
			auto pkg = fp::RawPackageInfo::fromJson(pkg_json, report);
			if (pkg)
				packages.push_back(std::move(*pkg));
			else
				had_fatal = true;
		}

		auto tasks_array = js::getArray(json, "tasks", "Manifest requires a tasks array!", report);
		if (!tasks_array) return {};

		std::vector<RawTask> tasks;
		tasks.reserve(tasks_array->size());
		for (const auto& task_json: *tasks_array) {
			auto task = RawTask::fromJson(task_json, report);
			if (task)
				tasks.push_back(std::move(*task));
			else
				had_fatal = true;
		}

		if (had_fatal) return {};

		return PackageCompilationManifest{
			.packages = std::move(packages),
			.tasks    = std::move(tasks),
		};
	}

	base::OkBad PackageCompilationManifest::verify(
		const manifest::DiagnosticReporter& report, bool allow_empty_packages
	) const {
		base::OkBad result = base::OK;

		if (packages.empty() and not allow_empty_packages) {
			report(
				"Empty packages list in manifest",
				"The manifest must contain at least one package, unless `--custom-std-path` is "
				"given.",
				true
			);
			result = base::BAD;
		}

		// Package names may repeat: a name is only the import name of a package (symbols carry
		// the id), and clashing imports inside one package are caught by the alias check below.
		std::unordered_set<base::StrID>              package_ids;
		std::unordered_map<base::StrID, base::StrID> id_to_name;
		for (const auto& pkg: packages) {
			if (!package_ids.insert(pkg.package_id).second) {
				report(
					base::strConcat("Duplicate package id in manifest: ", pkg.package_id.str()),
					"Two or more packages share the same id in the packages list. "
					"Each package id must be unique.",
					true
				);
				result = base::BAD;
			}
			id_to_name[pkg.package_id] = pkg.package_name;
		}

		for (const auto& pkg: packages) {
			std::unordered_set<base::StrID> dep_ids;
			std::unordered_set<base::StrID> dep_aliases;
			for (const auto& dep: pkg.dependencies) {
				if (!package_ids.contains(dep.package_id)) {
					report(
						base::strConcat(
							"Unknown dependency package: ",
							dep.package_id.str(),
							" (in package ",
							pkg.package_name.str(),
							")"
						),
						"Every dependency must have a corresponding entry in the packages list.",
						true
					);
					result = base::BAD;
				}
				if (!dep_ids.insert(dep.package_id).second) {
					report(
						base::strConcat(
							"Duplicate dependency: ",
							dep.package_id.str(),
							" (in package ",
							pkg.package_name.str(),
							")"
						),
						"A package cannot list the same dependency twice.",
						true
					);
					result = base::BAD;
				}
				base::StrID effective_alias = dep.alias.copyValueOr(id_to_name[dep.package_id]);
				if (!dep_aliases.insert(effective_alias).second) {
					report(
						base::strConcat(
							"Duplicate dependency alias: ",
							effective_alias.str(),
							" (in package ",
							pkg.package_name.str(),
							")"
						),
						"A package cannot have two dependencies sharing the same alias. "
						"A dependency without an explicit alias uses its target package's name "
						"as the alias.",
						true
					);
					result = base::BAD;
				}
			}
		}

		return result;
	}

}  // namespace compiler::driver
