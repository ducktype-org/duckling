// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <archiver/archive.hpp>
#include <driver/diagnostics/log_helpers.hpp>
#include <driver/exit.hpp>
#include <driver/initialize.hpp>
#include <driver/manifest/manifest.hpp>
#include <driver/operations/generic_operations.hpp>
#include <driver/task/task.hpp>
#include <frontend/module_tree/functors.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <global_state/backend_options.hpp>
#include <global_state/global_logger.hpp>
#include <global_state/packages.hpp>

#include <base/except/exceptions.hpp>
#include <base/extend_cpp/variant_match.hpp>
#include <base/pointers/box.hpp>
#include <base/str/str_utils.hpp>

#include <diagnostic/logger.hpp>
#include <diagnostic/module_flags/module_flags.hpp>
#include <filesystem/file_path.hpp>
#include <tester/tester.hpp>

#include <json/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace compiler;

namespace {
	std::vector<std::string> rewriteBuildPaths(
		const std::vector<std::string>& options, const fs::FilePath& artifacts_path
	) {
		const std::string        build_prefix = "build/";
		const std::string        replacement  = artifacts_path.getPath().string() + "/";
		std::vector<std::string> result{};
		for (auto path: options) {
			size_t pos = 0;
			if ((pos = path.find(build_prefix)) != std::string::npos)
				result.push_back(path.replace(pos, build_prefix.size(), replacement));
		}
		return result;
	}
}

class PackagesTest final: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS PackagesTest

	fs::FilePath artifacts_path = fs::FileManager::createRandomTempDirectory().getFilePath();
	driver::PackageCompilationManifest manifest{};

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(packagesRegisteredInGlobalState);
		TESTER_ADD_TEST(compilePackagesFromManifest);
		TESTER_ADD_TEST(taskMissingPackageFails);
		TESTER_ADD_TEST(globalStatePackageLookup);
		TESTER_ADD_TEST(archiverFailurePaths);
		TESTER_ADD_TEST(archiverBundlesMembersOfOtherArchives);
		TESTER_ADD_TEST(archiverBundlingFailurePaths);
	}

protected:
	void beforeAll() override {
		global_state::setters::setGlobalLogger(makeBox<dia::Logger>());
		dia::configureImmediatePrint(&std::cerr);

		manifest = loadManifest();

		auto init_result = compiler::driver::initializeTheCompiler(
			compiler::driver::CompilerModeOfOperationAndOptions::PackageCompilationMode{
				.packages_info = manifest.packages,
				.compilation_artifacts = {
					.artifacts_path = artifacts_path,
				},
				.backend_options = {
					.llvm_backend = global_state::BackendOptions::LLVMBackend{},
				},
				.debug_options         = {},
				.incremental           = {},
				.execution_options     = { .worker_count = 1 },
				.stdlib_options = {},
			}
		);

		ASSERT_TRUE(init_result.status().isOk());
	}

	void afterAll() override {
		compiler::driver::exit();
		std::filesystem::remove_all(artifacts_path.getPath());
	}

private:
	driver::PackageCompilationManifest loadManifest() {
		const auto    manifest_path = fs::FilePath(path("modules/packages/manifest.json"));
		std::ifstream in(manifest_path.getPath());
		assertTrue(in.is_open(), "Failed to open packages manifest for driver tests");

		nlohmann::json manifest_json = nlohmann::json::parse(in, nullptr, true, true);
		auto           manifest_opt  = driver::PackageCompilationManifest::fromJson(
            manifest_json, compiler::driver::diagnostics::makeGlobalLoggerReporter()
        );
		ASSERT_HAS_VALUE(manifest_opt, "Failed to parse packages manifest");
		assertTrue(
			manifest_opt->verify(compiler::driver::diagnostics::makeGlobalLoggerReporter()).isOk(),
			"Manifest verification failed"
		);

		for (auto& package_info: manifest_opt->packages)
			package_info.package_path = fs::FilePath(path(package_info.package_path.string()));

		return std::move(*manifest_opt);
	}

	void packagesRegisteredInGlobalState() {
		const auto& packages = global_state::getPackages();
		ASSERT_EQUAL(packages.size(), manifest.packages.size());

		std::unordered_set<std::string> expected_names;
		for (const auto& pkg: manifest.packages) expected_names.insert(pkg.package_name.str());

		for (const auto& pkg: packages) {
			auto package_id = pkg.getPackageID().str();
			assertTrue(expected_names.contains(package_id), "Unexpected package in global state");

			auto root_id  = pkg.getRootModule().illegalAccess().getID();
			auto root_ref = frontend::getModuleRef(root_id);
			ASSERT_EQUAL(root_ref->getName().str(), package_id);
		}

		auto get_dep_ids = [](const frontend::packages::PackageInfo& pkg) {
			std::unordered_set<std::string> deps;
			for (const auto& dep: pkg.getDependencies().illegalAccess())
				deps.insert(dep.illegalAccess().getPackage().illegalAccess().getID().str());
			return deps;
		};

		std::unordered_map<std::string, std::unordered_set<std::string>> expected_deps{
			{ "lib_a", {} },
			{ "lib_b", { "lib_a" } },
			{ "app1", { "lib_a", "lib_b" } },
			{ "app2", { "lib_a" } },
		};

		for (const auto& pkg: packages) {
			auto deps = get_dep_ids(pkg);
			ASSERT_TRUE(expected_deps.contains(pkg.getPackageID().str()));
			ASSERT_TRUE(deps == expected_deps.at(pkg.getPackageID().str()));
		}
	}

	void compilePackagesFromManifest() {
		std::vector<driver::PackageCompilationTask> tasks;
		tasks.reserve(manifest.tasks.size());

		for (const auto& raw_task: manifest.tasks) {
			auto task_opt = driver::convertRawTaskToTask(
				raw_task,
				driver::options_types::StdLibOptions{},
				compiler::driver::diagnostics::makeGlobalLoggerReporter()
			);
			ASSERT_HAS_VALUE(task_opt);
			ASSERT_TRUE(task_opt->type == driver::TaskType::PackageCompilation);
			auto task_data = std::get<driver::PackageCompilationTask>(task_opt->task_data);
			tasks.push_back(std::move(task_data));
		}

		for (auto& task: tasks) {
			if (auto* target_exe
			    = std::get_if<driver::BuildTargetLLVMExecutable>(&task.build_target)) {
				target_exe->linking_options.additional_link_options = rewriteBuildPaths(
					target_exe->linking_options.additional_link_options, artifacts_path
				);
			}
		}

		ASSERT_TRUE(driver::compilePackages(tasks).isOk());

		const std::vector<std::string> expected_outputs{
			"lib_a.a",      "lib_b.a",      "lib_a_dvm.dbc", "lib_b_dvm.dbc",
			"app1_dvm.dbc", "app2_dvm.dbc", "app1.exe",      "app2.exe",
		};

		for (const auto& output: expected_outputs) {
			auto output_path = artifacts_path.getPath() / output;
			assertTrue(
				std::filesystem::exists(output_path),
				base::strConcat("Missing package artifact: ", output_path.string())
			);
		}
	}

	void taskMissingPackageFails() {
		driver::RawPackageCompilationTask raw_task{
			.package_id   = base::StrID("missing_package"),
			.build_target = driver::BuildTargetLLVM{},
		};
		driver::RawTask raw{
			.type      = driver::TaskType::PackageCompilation,
			.task_data = raw_task,
		};

		auto result = driver::convertRawTaskToTask(
			raw,
			driver::options_types::StdLibOptions{},
			compiler::driver::diagnostics::makeGlobalLoggerReporter()
		);
		ASSERT_NO_VALUE(result);
		ASSERT_TRUE(global_state::getGlobalLogger()->hasErrors());
	}

	void globalStatePackageLookup() {
		const auto& packages = global_state::getPackages();
		ASSERT_TRUE(!packages.empty());
		const auto existing_id = packages.front().getPackageID();

		auto found = global_state::getPackageLookup(existing_id).illegalAccess();
		ASSERT_HAS_VALUE(found);
		ASSERT_EQUAL(
			global_state::getPackageInfo(found.value().illegalAccess())->getPackageID(), existing_id
		);

		auto missing
			= global_state::getPackageLookup(base::StrID("definitely_missing")).illegalAccess();
		ASSERT_NO_VALUE(missing);

		assertThrows<base::Panic>(
			[&]() {
				std::ignore
					= global_state::getPackageInfo(compiler::frontend::packages::PackageAccessLocked(
													   base::StrID("definitely_missing")
					)
			                                           .illegalAccess());
			},
			"Expected panic for missing package"
		);

		auto removed_id  = packages.back().getPackageID();
		auto root_module = packages.back().getRootModule().illegalAccess().getID();
		global_state::setters::removePackage(root_module);
		auto removed = global_state::getPackageLookup(removed_id).illegalAccess();
		ASSERT_NO_VALUE(removed);
	}

	void archiverFailurePaths() {
		auto temp_dir  = fs::FileManager::createRandomTempDirectory();
		auto temp_path = temp_dir.getFilePath().getPath();

		auto collection = makeBox<artifacts::ArtifactCollection>(temp_path);
		auto output     = collection->fileArtifactAtOrNew(base::StrID("out.a"));

		archiver::ArchivingOptions bad_archiver_opts{ .archiver_path = std::string("/no/such/ar") };
		auto command_result = archiver::createArchive(output, {}, bad_archiver_opts);
		ASSERT_TRUE(command_result.isBad());

		std::error_code remove_ec;
		std::filesystem::remove_all(temp_path, remove_ec);
	}

	void archiverBundlesMembersOfOtherArchives() {
		auto temp_dir  = fs::FileManager::createRandomTempDirectory();
		auto temp_path = temp_dir.getFilePath().getPath();

		auto collection = makeBox<artifacts::ArtifactCollection>(temp_path);
		auto write_file = [&](std::string_view name, std::string_view content) {
			auto artifact = collection->fileArtifactAtOrNew(base::StrID(name));
			std::ofstream(artifact.file.getFilePath().native()) << content;
			return artifact;
		};
		auto read_file = [](const artifacts::FileArtifact& artifact) {
			std::ifstream stream(artifact.file.getFilePath().native(), std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(stream), {});
		};

		auto inner_input = write_file("inner_member", "inner content");
		auto inner       = collection->fileArtifactAtOrNew(base::StrID("inner.a"));
		ASSERT_TRUE(archiver::createArchive(inner, { inner_input }, {}).isOk());

		auto                       outer_input = write_file("outer_member", "outer content");
		auto                       outer = collection->fileArtifactAtOrNew(base::StrID("outer.a"));
		archiver::ArchivingOptions bundle_opts{
			.archiver_path    = {},
			.bundled_archives = { inner.file.getFilePath().native() },
		};
		ASSERT_TRUE(archiver::createArchive(outer, { outer_input }, bundle_opts).isOk());

		// The members of `inner.a` are copied, not `inner.a` itself; member names are stored
		// without their directory.
		auto content = read_file(outer);
		ASSERT_TRUE(content.starts_with("!<arch>\n"));
		ASSERT_TRUE(content.contains("outer_member"));
		ASSERT_TRUE(content.contains("outer content"));
		ASSERT_TRUE(content.contains("inner_member"));
		ASSERT_TRUE(content.contains("inner content"));
		ASSERT_TRUE(!content.contains("inner.a"));
		ASSERT_TRUE(!content.contains(temp_path.string()));

		// The archive is deterministic: writing it again gives the same bytes.
		ASSERT_TRUE(archiver::createArchive(outer, { outer_input }, bundle_opts).isOk());
		ASSERT_EQUAL(read_file(outer), content);

		std::error_code remove_ec;
		std::filesystem::remove_all(temp_path, remove_ec);
	}

	void archiverBundlingFailurePaths() {
		auto temp_dir  = fs::FileManager::createRandomTempDirectory();
		auto temp_path = temp_dir.getFilePath().getPath();

		auto collection = makeBox<artifacts::ArtifactCollection>(temp_path);
		auto output     = collection->fileArtifactAtOrNew(base::StrID("out.a"));

		auto not_an_archive = collection->fileArtifactAtOrNew(base::StrID("not_an_archive.a"));
		std::ofstream(not_an_archive.file.getFilePath().native()) << "plain text";

		archiver::ArchivingOptions missing_opts{
			.archiver_path    = {},
			.bundled_archives = { (temp_path / "missing.a").string() },
		};
		ASSERT_TRUE(archiver::createArchive(output, {}, missing_opts).isBad());

		archiver::ArchivingOptions invalid_opts{
			.archiver_path    = {},
			.bundled_archives = { not_an_archive.file.getFilePath().native() },
		};
		ASSERT_TRUE(archiver::createArchive(output, {}, invalid_opts).isBad());

		archiver::ArchivingOptions external_opts{
			.archiver_path    = std::string("ar"),
			.bundled_archives = { not_an_archive.file.getFilePath().native() },
		};
		ASSERT_TRUE(archiver::createArchive(output, {}, external_opts).isBad());

		std::error_code remove_ec;
		std::filesystem::remove_all(temp_path, remove_ec);
	}
};

TESTER_COMMON_MAIN("/src/compiler/driver/driver/tests/")
