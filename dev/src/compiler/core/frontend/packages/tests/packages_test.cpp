// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/packages/packages.hpp>
#include <frontend/packages/standard_packages.hpp>

#include <base/pointers/box.hpp>
#include <base/str/str_utils.hpp>

#include <filesystem/file.hpp>
#include <hashing/add_to_hash.hpp>
#include <hashing/component_hash.hpp>
#include <query_framework/entry/with_context_do.hpp>
#include <ser/base/all.hpp>
#include <ser/ser.hpp>
#include <ser/std/all.hpp>
#include <tester/tester.hpp>

#include <json/json.hpp>

#include <algorithm>
#include <cstddef>
#include <sstream>
#include <vector>

using namespace compiler::frontend::packages;

namespace {
	struct TestReporter {
		int errors   = 0;
		int warnings = 0;

		DiagnosticReporter callback() {
			return [this](std::string_view, std::string_view, bool is_error) {
				if (is_error)
					++errors;
				else
					++warnings;
			};
		}
	};
}

class PackagesTest final: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS PackagesTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(parseDependencySuccess);
		TESTER_ADD_TEST(parseDependencyMissingNameFails);
		TESTER_ADD_TEST(parseDependencyAliasWrongTypeFails);
		TESTER_ADD_TEST(parsePackageSuccess);
		TESTER_ADD_TEST(parsePackageUnknownFieldsWarn);
		TESTER_ADD_TEST(parsePackageBadFeaturesFails);
		TESTER_ADD_TEST(parsePackageVersionWrongTypeFails);
		TESTER_ADD_TEST(parsePackageDependenciesNotArrayFails);
		TESTER_ADD_TEST(packageSideInputKeysRoundTrip);
		TESTER_ADD_TEST(packageDependenciesAccessUnlock);
		TESTER_ADD_TEST(filterUndeclaredDependenciesDropsMissing);
		TESTER_ADD_TEST(createPackageInfoSuccess);
		TESTER_ADD_TEST(createPackageInfoMissingMainFails);
		TESTER_ADD_TEST(packageIDValidation);
		TESTER_ADD_TEST(packageIDSanitization);
		TESTER_ADD_TEST(createPackageInfoInvalidIDFails);
		TESTER_ADD_TEST(packageLookupKeyRoundTrip);
		TESTER_ADD_TEST(packageNameAndLookupAccessUnlock);
		TESTER_ADD_TEST(standardPackagesDeclaredAfterTheirDependencies);
	}

private:
	void parseDependencySuccess() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({ "id": "dep", "alias": "alias" })");
		auto         dep  = RawDependencyInfo::fromJson(json, reporter.callback());
		ASSERT_HAS_VALUE(dep);
		ASSERT_EQUAL(dep->package_id.str(), std::string("dep"));
		ASSERT_HAS_VALUE(dep->alias);
		ASSERT_EQUAL(dep->alias.value().str(), std::string("alias"));
		ASSERT_EQUAL(reporter.errors, 0);
	}

	void parseDependencyMissingNameFails() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({ "alias": "alias" })");
		auto         dep  = RawDependencyInfo::fromJson(json, reporter.callback());
		ASSERT_NO_VALUE(dep);
		ASSERT_TRUE(reporter.errors > 0);
	}

	void parseDependencyAliasWrongTypeFails() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({ "id": "dep", "alias": 123 })");
		auto         dep  = RawDependencyInfo::fromJson(json, reporter.callback());
		ASSERT_NO_VALUE(dep);
		ASSERT_TRUE(reporter.errors > 0);
	}

	void parsePackageSuccess() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({
            "id": "pkg_id",
            "name": "pkg",
            "path": "VFS:/packages/pkg.dk",
            "version": "1.2.3",
            "features": ["f1", "f2"],
            "dependencies": [
                { "id": "dep" }
            ]
        })");
		auto         pkg  = RawPackageInfo::fromJson(json, reporter.callback());
		ASSERT_HAS_VALUE(pkg);
		ASSERT_EQUAL(pkg->package_id.str(), std::string("pkg_id"));
		ASSERT_EQUAL(pkg->package_name.str(), std::string("pkg"));
		ASSERT_EQUAL(pkg->version.str(), std::string("1.2.3"));
		ASSERT_EQUAL(pkg->features.size(), 2u);
		ASSERT_EQUAL(pkg->dependencies.size(), 1u);
		ASSERT_EQUAL(pkg->dependencies[0].package_id.str(), std::string("dep"));
		ASSERT_EQUAL(reporter.errors, 0);
	}

	void parsePackageUnknownFieldsWarn() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({
            "id": "pkg",
            "name": "pkg",
            "path": "VFS:/packages/pkg.dk",
            "weird": 123,
            "dependencies": []
        })");
		auto         pkg  = RawPackageInfo::fromJson(json, reporter.callback());
		ASSERT_HAS_VALUE(pkg);
		ASSERT_EQUAL(reporter.errors, 0);
		ASSERT_TRUE(reporter.warnings > 0);
	}

	void parsePackageBadFeaturesFails() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({
            "id": "pkg",
            "name": "pkg",
            "path": "VFS:/packages/pkg.dk",
            "features": ["ok", 123],
            "dependencies": []
        })");
		auto         pkg  = RawPackageInfo::fromJson(json, reporter.callback());
		ASSERT_NO_VALUE(pkg);
		ASSERT_TRUE(reporter.errors > 0);
	}

	void parsePackageVersionWrongTypeFails() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({
            "id": "pkg",
            "name": "pkg",
            "path": "VFS:/packages/pkg.dk",
            "version": 123,
            "dependencies": []
        })");
		auto         pkg  = RawPackageInfo::fromJson(json, reporter.callback());
		ASSERT_NO_VALUE(pkg);
		ASSERT_TRUE(reporter.errors > 0);
	}

	void parsePackageDependenciesNotArrayFails() {
		TestReporter reporter;
		auto         json = nlohmann::json::parse(R"({
            "id": "pkg",
            "name": "pkg",
            "path": "VFS:/packages/pkg.dk",
            "dependencies": { "id": "dep" }
        })");
		auto         pkg  = RawPackageInfo::fromJson(json, reporter.callback());
		ASSERT_NO_VALUE(pkg);
		ASSERT_TRUE(reporter.errors > 0);
	}

	void packageSideInputKeysRoundTrip() {
		hashing::ComponentHash::HashAlg hasher;
		hashing::addToHash(hasher, base::StrID("pkg"));
		auto pkg_hash = hasher.finalize();

		KeyOf_PackageSideInput pkg_key{ pkg_hash };
		std::ignore = pkg_key.queryStablePerfectHash();

		auto count_key = KeyOf_PackageDependencyCountSideInput::computeHash(base::StrID("pkg"), 3u);
		std::ignore    = count_key.queryStablePerfectHash();

		KeyOf_PackageDependencyAliasSideInput alias_key{
			.package_hash      = pkg_hash,
			.alias             = base::StrID("alias"),
			.found             = true,
			.target_package_id = base::StrID("dep"),
		};
		std::ignore = alias_key.queryStablePerfectHash();

		// The key is an aggregate, so `ser` needs nothing from it to put it in the stream
		std::vector<std::byte> bytes;
		ASSERT_TRUE(ser::write(bytes, alias_key).has_value());
		auto decoded = ser::read<KeyOf_PackageDependencyAliasSideInput>(bytes);
		ASSERT_TRUE(decoded.has_value());
		ASSERT_TRUE(decoded->value == alias_key);

		std::ostringstream os;
		alias_key.prettyPrint(os);
		ASSERT_TRUE(!os.str().empty());

		KeyOf_PackageDependencyAliasSideInput missing_key{
			.package_hash      = pkg_hash,
			.alias             = base::StrID("missing"),
			.found             = false,
			.target_package_id = {},
		};
		std::vector<std::byte> missing_bytes;
		ASSERT_TRUE(ser::write(missing_bytes, missing_key).has_value());
		auto missing_decoded = ser::read<KeyOf_PackageDependencyAliasSideInput>(missing_bytes);
		ASSERT_TRUE(missing_decoded.has_value());
		ASSERT_TRUE(missing_decoded->value == missing_key);
	}

	void packageDependenciesAccessUnlock() {
		TestReporter reporter;
		auto         main_file = fs::FileManager::createRandomVirtualFile("fn main() {}", ".dk");

		RawPackageInfo raw{
			.package_id   = base::StrID("pkg"),
			.package_name = base::StrID("pkg"),
			.version      = base::StrID("1.0.0"),
			.package_path = main_file.getFilePath(),
			.features     = {},
			.dependencies = {
				RawDependencyInfo{ .package_id = base::StrID("dep"), .alias = {} },
				RawDependencyInfo{ .package_id = base::StrID("lib"), .alias = base::StrID("l") },
			},
		};
		RawPackageInfo dep{
			.package_id   = base::StrID("dep"),
			.package_name = base::StrID("dep"),
			.version      = base::StrID("1.0.0"),
			.package_path = main_file.getFilePath(),
			.features     = {},
			.dependencies = {},
		};
		RawPackageInfo lib{
			.package_id   = base::StrID("lib"),
			.package_name = base::StrID("lib"),
			.version      = base::StrID("1.0.0"),
			.package_path = main_file.getFilePath(),
			.features     = {},
			.dependencies = {},
		};


		auto pkg_info = createPackageInfo(raw, { raw, dep, lib }, reporter.callback());
		ASSERT_HAS_VALUE(pkg_info);
		ASSERT_EQUAL(reporter.errors, 0);

		query::utils::withContextDo([&](query::Context& ctx) {
			auto deps = pkg_info->getDependencies().unlock(ctx);
			ASSERT_EQUAL(deps.size(), 2u);

			auto dep_pkg = deps[0].unlock(ctx).getPackage().unlock(ctx);
			ASSERT_EQUAL(dep_pkg.getID().str(), std::string("dep"));

			auto alias_dep = pkg_info->getPackageDependencyByAlias(base::StrID("l")).unlock(ctx);
			ASSERT_HAS_VALUE(alias_dep);
			ASSERT_EQUAL(alias_dep.value().unlock(ctx).getID().str(), std::string("lib"));

			auto missing
				= pkg_info->getPackageDependencyByAlias(base::StrID("missing")).unlock(ctx);
			ASSERT_NO_VALUE(missing);
		});

		fs::FileManager::deleteFile(main_file);
	}

	void filterUndeclaredDependenciesDropsMissing() {
		TestReporter                reporter;
		std::vector<RawPackageInfo> packages;
		packages.push_back(RawPackageInfo{
			.package_id   = base::StrID("a"),
			.package_name = base::StrID("a"),
			.version      = base::StrID("1"),
			.package_path = fs::FilePath("VFS:/packages/a"),
			.features     = {},
			.dependencies = {
				RawDependencyInfo{ .package_id = base::StrID("b"), .alias = {} },
				RawDependencyInfo{ .package_id = base::StrID("missing"), .alias = {} },
			},
		});
		packages.push_back(RawPackageInfo{
			.package_id   = base::StrID("b"),
			.package_name = base::StrID("b"),
			.version      = base::StrID("1"),
			.package_path = fs::FilePath("VFS:/packages/b"),
			.features     = {},
			.dependencies = {},
		});

		filterUndeclaredDependencies(packages, reporter.callback());
		ASSERT_EQUAL(packages[0].dependencies.size(), 1);
		ASSERT_EQUAL(packages[0].dependencies[0].package_id.str(), std::string("b"));
		ASSERT_TRUE(reporter.errors > 0);
	}

	void createPackageInfoSuccess() {
		TestReporter   reporter;
		auto           main_file = fs::FileManager::createRandomVirtualFile("fn main() {}", ".dk");
		RawPackageInfo raw{
			.package_id   = base::StrID("pkg"),
			.package_name = base::StrID("pkg"),
			.version      = base::StrID("1.0.0"),
			.package_path = main_file.getFilePath(),
			.features     = { base::StrID("f1") },
			.dependencies = { RawDependencyInfo{ .package_id = base::StrID("dep"), .alias = {} } },
		};
		RawPackageInfo dep{
			.package_id   = base::StrID("dep"),
			.package_name = base::StrID("dep"),
			.version      = base::StrID("1.0.0"),
			.package_path = main_file.getFilePath(),
			.features     = {},
			.dependencies = {},
		};
		auto pkg_info = createPackageInfo(raw, { raw, dep }, reporter.callback());
		ASSERT_HAS_VALUE(pkg_info);
		ASSERT_EQUAL(pkg_info->getVersion().str(), std::string("1.0.0"));
		ASSERT_EQUAL(pkg_info->getFeatures()->size(), 1);
		auto deps = pkg_info->getDependencies().illegalAccess();
		ASSERT_EQUAL(deps.size(), 1);
		ASSERT_EQUAL(deps[0].illegalAccess().getAlias().str(), std::string("dep"));
		ASSERT_EQUAL(reporter.errors, 0);

		fs::FileManager::deleteFile(main_file);
	}

	void createPackageInfoMissingMainFails() {
		TestReporter   reporter;
		auto           empty_dir = fs::FileManager::createRandomVirtualDirectory();
		RawPackageInfo raw{
			.package_id   = base::StrID("pkg"),
			.package_name = base::StrID("pkg"),
			.version      = base::StrID("1.0.0"),
			.package_path = empty_dir.getFilePath(),
			.features     = {},
			.dependencies = {},
		};

		auto pkg_info = createPackageInfo(raw, { raw }, reporter.callback());
		ASSERT_NO_VALUE(pkg_info);
		ASSERT_TRUE(reporter.errors > 0);

		fs::FileManager::deleteFolder(empty_dir, true);
	}

	void packageIDValidation() {
		ASSERT_TRUE(isValidPackageID("pkg"));
		ASSERT_TRUE(isValidPackageID("_pkg"));
		ASSERT_TRUE(isValidPackageID("Pkg_2"));
		ASSERT_TRUE(isValidPackageID("_"));

		ASSERT_TRUE(!isValidPackageID(""));
		ASSERT_TRUE(!isValidPackageID("2pkg"));
		ASSERT_TRUE(!isValidPackageID("my-pkg"));
		ASSERT_TRUE(!isValidPackageID("my.pkg"));
		ASSERT_TRUE(!isValidPackageID("pkg@1"));
		ASSERT_TRUE(!isValidPackageID("caf\xC3\xA9"));
	}

	void packageIDSanitization() {
		ASSERT_EQUAL(sanitizePackageID("pkg").str(), std::string("pkg"));
		ASSERT_EQUAL(sanitizePackageID("my-pkg.v2").str(), std::string("my_pkg_v2"));
		ASSERT_EQUAL(sanitizePackageID("2pkg").str(), std::string("_2pkg"));
		ASSERT_EQUAL(sanitizePackageID("-pkg").str(), std::string("__pkg"));
		ASSERT_EQUAL(sanitizePackageID("").str(), std::string("_"));

		for (std::string_view raw: { "pkg", "my-pkg.v2", "2pkg", "", "a b", "caf\xC3\xA9" })
			ASSERT_TRUE(isValidPackageID(sanitizePackageID(raw).strView()));
	}

	void createPackageInfoInvalidIDFails() {
		TestReporter   reporter;
		auto           main_file = fs::FileManager::createRandomVirtualFile("fun main() {}", ".dk");
		RawPackageInfo raw{
			.package_id   = base::StrID("my-pkg"),
			.package_name = base::StrID("my-pkg"),
			.version      = base::StrID("1.0.0"),
			.package_path = main_file.getFilePath(),
			.features     = {},
			.dependencies = {},
		};

		auto pkg_info = createPackageInfo(raw, { raw }, reporter.callback());
		ASSERT_NO_VALUE(pkg_info);
		ASSERT_EQUAL(reporter.errors, 1);

		fs::FileManager::deleteFile(main_file);
	}

	void packageLookupKeyRoundTrip() {
		for (bool found: { true, false }) {
			KeyOf_PackageLookupSideInput key{ .package_id = base::StrID("core"), .found = found };
			std::vector<std::byte>       bytes;
			ASSERT_TRUE(ser::write(bytes, key).has_value());
			auto decoded = ser::read<KeyOf_PackageLookupSideInput>(bytes);
			ASSERT_TRUE(decoded.has_value());
			ASSERT_TRUE(decoded->value == key);

			std::ostringstream os;
			key.prettyPrint(os);
			ASSERT_TRUE(!os.str().empty());
		}

		// Both outcomes of a lookup are distinct dependencies.
		KeyOf_PackageLookupSideInput found{ .package_id = base::StrID("core"), .found = true };
		KeyOf_PackageLookupSideInput missing{ .package_id = base::StrID("core"), .found = false };
		ASSERT_TRUE(found.queryStablePerfectHash() != missing.queryStablePerfectHash());

		// The name side input changes with the name, but not only with the id.
		auto name_a = KeyOf_PackageNameSideInput::computeHash(base::StrID("pkg"), base::StrID("a"));
		auto name_b = KeyOf_PackageNameSideInput::computeHash(base::StrID("pkg"), base::StrID("b"));
		ASSERT_TRUE(name_a.queryStablePerfectHash() != name_b.queryStablePerfectHash());
	}

	void packageNameAndLookupAccessUnlock() {
		TestReporter   reporter;
		auto           main_file = fs::FileManager::createRandomVirtualFile("fun main() {}", ".dk");
		RawPackageInfo raw{
			.package_id   = base::StrID("pkg"),
			.package_name = base::StrID("pkg_name"),
			.version      = base::StrID("1.0.0"),
			.package_path = main_file.getFilePath(),
			.features     = {},
			.dependencies = {},
		};
		auto pkg_info = createPackageInfo(raw, { raw }, reporter.callback());
		ASSERT_HAS_VALUE(pkg_info);

		query::utils::withContextDo([&](query::Context& ctx) {
			ASSERT_EQUAL(pkg_info->getName().unlock(ctx).str(), std::string("pkg_name"));

			auto found = PackageLookupAccessLocked(base::StrID("pkg"), true).unlock(ctx);
			ASSERT_HAS_VALUE(found);
			ASSERT_EQUAL(found.value().unlock(ctx).getID().str(), std::string("pkg"));

			auto missing = PackageLookupAccessLocked(base::StrID("missing"), false).unlock(ctx);
			ASSERT_NO_VALUE(missing);
		});

		fs::FileManager::deleteFile(main_file);
	}

	void standardPackagesDeclaredAfterTheirDependencies() {
		// The native link order of the standard library is the reverse declaration order, so
		// every dependency of a package has to be declared before it.
		const auto& ids = standardLibraryPackageIds();
		for (usize i{ 0 }; i < standardLibraryPackages().size(); i++) {
			for (const auto& dependency: standardLibraryPackages().at(i).dependencies) {
				auto it = std::ranges::find(ids, dependency);
				ASSERT_TRUE(it != ids.end());
				ASSERT_TRUE(static_cast<usize>(it - ids.begin()) < i);
			}
		}
	}

public:
	~PackagesTest() override = default;
};

TESTER_COMMON_MAIN("/src/compiler/core/frontend/packages/tests/");
