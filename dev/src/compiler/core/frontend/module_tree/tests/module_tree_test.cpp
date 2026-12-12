// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/module_tree/functors.hpp>
#include <frontend/module_tree/module_flags/module_flags.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/module_tree/module_tree_builder.hpp>
#include <frontend/module_tree/module_tree_modifier.hpp>
#include <frontend/module_tree/queries.hpp>
#include <frontend/module_tree/script_module_tree.hpp>
#include <frontend/module_tree/standard_module_tree.hpp>
#include <frontend/packages/access.hpp>

#include <base/config/build_type.hpp>
#include <base/except/exceptions.hpp>
#include <base/types/expected_utils.hpp>

#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/entry/with_context_do.hpp>
#include <tester/tester.hpp>

using namespace compiler::frontend;

namespace {
	auto getRef(AccessLocked<ModuleID> access) {
		return GetModuleID_Functor::getModRefUseOnlyWhenYouKnowWhatYouAreDoingThisCanModifyInput(
			access.illegalAccess().getID()
		);
	}

	auto getRef(AccessLocked<FileID> access) {
		return GetFileID_Functor::getFileRefUseOnlyWhenYouKnowWhatYouAreDoingThisCanModifyInput(
			access.illegalAccess().getID()
		);
	}

	// Helper to check if a submodule exists by name
	bool hasSubmodule(const std::vector<ModuleAccessLocked>& submodules, base::StrID name) {
		for (const auto& submod: submodules)
			if (getRef(submod)->getName() == name) return true;
		return false;
	}

	// Helper to get a submodule by name
	ModuleAccessLocked getSubmodule(
		const std::vector<ModuleAccessLocked>& submodules, base::StrID name
	) {
		for (const auto& submod: submodules)
			if (getRef(submod)->getName() == name) return submod;
		throw std::out_of_range("Submodule not found");
	}

	// Helper to list the submodules of a standard module outside queries
	std::vector<ModuleAccessLocked> submodulesOf(base::CRef<ModuleTree> module) {
		return module->as<StandardModuleTreeNode>()->getSubmodules().illegalAccess();
	}

	// Helper to access the other files of a standard module
	const base::HashMap<base::StrID, std::vector<fs::File>>& otherFilesOf(
		base::CRef<ModuleTree> module
	) {
		return module->as<StandardModuleTreeNode>()->getOtherFiles();
	}
}

class ModuleTreeTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS ModuleTreeTest

	// This regex catches anything, that starts with '.' or '$'.
	const std::regex test_regex = std::regex(R"(\..*|\$.*)");

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(parseModule);
		TESTER_ADD_TEST(testOtherFeatures);
		TESTER_ADD_TEST(testQueries);
		TESTER_ADD_TEST(testParseDirectoryLikeFsTree);
		TESTER_ADD_TEST(testVirtualFilesLikeModuleTree);
		TESTER_ADD_TEST(testModuleTreeModifierVariants);
		TESTER_ADD_TEST(testManualModuleTreeBuilder);
		TESTER_ADD_TEST(testModuleLoop);
		TESTER_ADD_TEST(testModuleRemovalOperations);
		TESTER_ADD_TEST(testModuleRecursiveRemoval);
		TESTER_ADD_TEST(testComponentHash);
		TESTER_ADD_TEST(testPrintModuleTree);
		TESTER_ADD_TEST(testFileResolverSubstitution);
		TESTER_ADD_TEST(testReplChainParentStructure);
		TESTER_ADD_TEST(testReplChainKindSpecificHash);
		TESTER_ADD_TEST(testScriptFileInDirectory);
		TESTER_ADD_TEST(testScriptFileWithParseError);
		TESTER_ADD_TEST(testEmptyScriptFile);
	}

protected:
	void beforeAll() override { ::compiler::frontend::use_module_modifier_remove = true; }

private:
	void testPrintModuleTree() {
		// Test with valid name
		auto temp_file            = fs::FileManager::createRandomVirtualFile("fn main() {}\n");
		auto dummy_module_builder = StandardModuleTreeBuilder::create();
		dummy_module_builder->setName(base::StrID("dummy"));
		dummy_module_builder->setPackageID(base::StrID("dummy_package"));
		dummy_module_builder->setMainSourceFile(temp_file);
		auto dummy_module = dummy_module_builder->finalize();
		auto module_id    = dummy_module->getModuleID();
		auto tree_str     = printModuleTree(module_id);
		assertTrue(
			tree_str.find("dummy") != std::string::npos, "Module tree should contain module name"
		);
		std::ignore = fs::FileManager::deleteFile(temp_file);

		// Test with no name (bad name)
		auto temp_file2      = fs::FileManager::createRandomVirtualFile("fn main() {}\n");
		auto no_name_builder = StandardModuleTreeBuilder::create();
		no_name_builder->setPackageID(base::StrID("no_name_package"));
		// do NOT set name
		no_name_builder->setMainSourceFile(temp_file2);
		auto        no_name_module = no_name_builder->finalize();
		auto        no_name_id     = no_name_module->getModuleID();
		auto        tree_str2      = printModuleTree(no_name_id);
		std::string hash_str       = no_name_id.queryUnstablePerfectHash().toStringHex();
		assertTrue(
			tree_str2.find("id:") != std::string::npos, "Output should contain 'id:' for bad name"
		);
		assertTrue(
			tree_str2.find(hash_str) != std::string::npos, "Output should contain module hash"
		);
		std::ignore = fs::FileManager::deleteFile(temp_file2);
	}

	void testFileResolverSubstitution() {
		auto root = fs::File(path("test_module"));

		// Substitute a buffer for awe.dk, leaving every other file on disk untouched. The twin
		// keeps the file name, exactly as the editor overlay does.
		auto substitute = fs::FileManager::createVirtualFile(
			fs::FilePath(path("test_module/awe.dk")).toVirtualPath(), "fn substituted() {}\n", true
		);

		std::vector<std::string> resolved;
		auto                     resolver = [&](const fs::File& disk_file) -> fs::File {
            resolved.push_back(disk_file.name());
            if (disk_file.name() == "awe.dk") return substitute;
            return disk_file;
		};

		auto module_id
			= StandardModuleTreeBuilder::create(
				  root, base::StrID("resolver_package_id"), resolver, test_regex, test_regex
			)
		          ->getModuleID();
		auto mt = getModuleRef(module_id);

		assertTrue(
			std::ranges::find(resolved, std::string("awe.dk")) != resolved.end(),
			"The resolver must see every file the walk finds"
		);

		ASSERT_TRUE(mt->hasMainSourceFile());
		ASSERT_EQUAL(2, submodulesOf(mt).size());

		auto awe = getSubmodule(submodulesOf(mt), base::StrID("awe"));
		ASSERT_TRUE(getRef(awe)->hasMainSourceFile());
		assertTrue(
			getFileRef(getRef(awe)->getMainSourceFile().illegalAccess().getID())
					->getFileIllegalAccess()
					.getFilePath()
				== substitute.getFilePath(),
			"The substituted file must back the module, not the one on disk"
		);

		auto another = getSubmodule(submodulesOf(mt), base::StrID("another"));
		assertTrue(
			getFileRef(getRef(another)->getMainSourceFile().illegalAccess().getID())
				->getFileIllegalAccess()
				.getFilePath()
				.isPhysical(),
			"Files the resolver passed through must still come from disk"
		);
		std::ignore = fs::FileManager::deleteFile(substitute);
	}

	void parseModule() {
		auto pth = fs::File(path("test_module"));
		auto mt  = StandardModuleTreeBuilder::create(
            pth, base::StrID("test_package_id"), identityFileResolver(), test_regex, test_regex
        );

		ASSERT_TRUE(mt->hasMainSourceFile());
		ASSERT_EQUAL(2, submodulesOf(mt).size());
		ASSERT_EQUAL(1, otherFilesOf(mt).size());

		auto another_module = getSubmodule(submodulesOf(mt), base::StrID("another"));
		ASSERT_TRUE(getRef(another_module)->hasMainSourceFile());
		ASSERT_EQUAL(
			2, otherFilesOf(getRef(another_module)).size()
		);  // 2, because there are 2 different file extensions
		ASSERT_EQUAL(2, otherFilesOf(getRef(another_module))[base::StrID(".txt")].size());
		ASSERT_EQUAL(1, otherFilesOf(getRef(another_module))[base::StrID("")].size());
		ASSERT_EQUAL(1, submodulesOf(getRef(another_module)).size());


		ASSERT_TRUE(hasSubmodule(submodulesOf(mt), base::StrID("awe")));
		auto awe_module = getSubmodule(submodulesOf(mt), base::StrID("awe"));
		ASSERT_EQUAL(0, submodulesOf(getRef(awe_module)).size());
		ASSERT_EQUAL(0, otherFilesOf(getRef(awe_module)).size());
		ASSERT_TRUE(getRef(awe_module)->hasMainSourceFile());
		ASSERT_EQUAL(
			"awe.dk", getRef(getRef(awe_module)->getMainSourceFile())->getFileIllegalAccess().name()
		);
	}

	void testModuleIDInSourceFile(base::CRef<ModuleTree> module) {
		std::cerr << "Testing module ID in source files for module: " << module->getName().strView()
				  << '\n';
		auto id = module->getModuleID();
		std::cerr << "Module id: " << id.queryUnstablePerfectHash() << '\n';
		std::cerr << "Main source file Module ID: "
				  << getRef(module->getMainSourceFile())
						 ->getModule()
						 .illegalAccess()
						 .getID()
						 .queryUnstablePerfectHash()
				  << '\n';
		ASSERT_EQUAL(
			id.queryUnstablePerfectHash(),
			getRef(module->getMainSourceFile())
				->getModule()
				.illegalAccess()
				.getID()
				.queryUnstablePerfectHash()
		);
	}

	void testOtherFeatures() {
		auto pth = fs::File(path("test_module"));
		auto mt  = StandardModuleTreeBuilder::create(pth, base::StrID("another_package_id"));

		ASSERT_EQUAL("test_module", mt->getName());
		ASSERT_TRUE(mt->hasMainSourceFile());
		ASSERT_EQUAL(
			"content123\n",
			base::valueOrPanic(getRef(mt->getMainSourceFile())->getFileIllegalAccess().getContent())
				.view()
		);
		ASSERT_TRUE(mt->getParentModule().empty());
		auto awe_module = getSubmodule(submodulesOf(mt), base::StrID("awe"));
		ASSERT_EQUAL(
			mt->getName(), getRef(getRef(awe_module)->getParentModule().value())->getName()
		);

		auto another_module = getSubmodule(submodulesOf(mt), base::StrID("another"));
		auto awesome_module
			= getSubmodule(submodulesOf(getRef(another_module)), base::StrID("awesome_module"));
		auto mod_module = getSubmodule(submodulesOf(getRef(awesome_module)), base::StrID("mod"));


		testModuleIDInSourceFile(getRef(awe_module));
		std::cerr << mt->prettyPrint() << '\n';
		testModuleIDInSourceFile(getRef(another_module));
		testModuleIDInSourceFile(getRef(awesome_module));
		testModuleIDInSourceFile(getRef(mod_module));
		testModuleIDInSourceFile(mt);

		ASSERT_NO_VALUE(mt->getParentModule(), "Root module has a parent");
		ASSERT_HAS_VALUE(
			getRef(awe_module)->getParentModule(), "Non-root module does not have a parent (1)"
		);
		ASSERT_HAS_VALUE(
			getRef(another_module)->getParentModule(), "Non-root module does not have a parent (2)"
		);
		ASSERT_HAS_VALUE(
			getRef(awesome_module)->getParentModule(), "Non-root module does not have a parent (3)"
		);
		ASSERT_HAS_VALUE(
			getRef(mod_module)->getParentModule(), "Non-root module does not have a parent (4)"
		);

		ASSERT_EQUAL(
			mt->getModuleID(), getRef(getRef(awe_module)->getParentModule().value())->getModuleID()
		);
		ASSERT_EQUAL(
			mt->getModuleID(),
			getRef(getRef(another_module)->getParentModule().value())->getModuleID()
		);
		ASSERT_EQUAL(
			getRef(another_module)->getModuleID(),
			getRef(getRef(awesome_module)->getParentModule().value())->getModuleID()
		);
		ASSERT_EQUAL(
			getRef(awesome_module)->getModuleID(),
			getRef(getRef(mod_module)->getParentModule().value())->getModuleID()
		);
	}

	void testQueries() {
		auto pth  = fs::File(path("test_module"));
		auto root = compiler::frontend::createModuleTreeWithRandomPackageID(pth);

		[[maybe_unused]] auto awe
			= query::entryPoint<QuerySubmodules>(root)->at(base::StrID("awe"));

		auto main_id = query::entryPoint<QueryMainSourceFile>(root);

		query::utils::withContextDo([&](query::Context& ctx) { getFilePST(ctx, main_id); });
	}

	void testParseDirectoryLikeFsTree() {
		// This test is adapted from the old FsTree parseDirectory test.
		const auto root = fs::File(path("test_directory_tree"));
		auto       mt   = StandardModuleTreeBuilder::create(
            root,
            base::StrID("test_package_id23423423"),
            identityFileResolver(),
            test_regex,
            test_regex
        );

		// Only files with valid names/extensions are included as source or other files.
		// Check that only the correct files and directories are present as submodules or files.
		// Since ModuleTree does not expose raw file names, we check via submodules and files.

		// Check submodules (directories)
		ASSERT_TRUE(hasSubmodule(submodulesOf(mt), base::StrID("another_directory")));
		ASSERT_EQUAL(false, hasSubmodule(submodulesOf(mt), base::StrID(".skipped_directory")));

		// Check files (source/other)
		bool found_file = false, found_file_txt = false, found_skipped = false;
		for (const auto& [ext, files]: otherFilesOf(mt)) {
			for (const auto& file: files) {
				if (file.name() == "file") found_file = true;
				if (file.name() == "file.txt") found_file_txt = true;
				if (file.name() == ".skipped_file") found_skipped = true;
			}
		}

		ASSERT_TRUE(found_file);
		ASSERT_TRUE(found_file_txt);
		ASSERT_EQUAL(false, found_skipped);

		// Check content of file.txt
		bool checked_content = false;
		for (const auto& [ext, files]: otherFilesOf(mt)) {
			for (const auto& file: files) {
				if (file.name() == "file.txt") {
					ASSERT_EQUAL("content\n", base::valueOrPanic(file.getContent()).view());
					checked_content = true;
				}
			}
		}
		ASSERT_TRUE(checked_content);

		// Check submodule's files
		auto another_dir = getSubmodule(submodulesOf(mt), base::StrID("another_directory"));
		ASSERT_EQUAL(0, otherFilesOf(getRef(another_dir)).size());
	}

	void testVirtualFilesLikeModuleTree() {
		// This test is adapted from the old FsTree virtual files test.
		// Create a virtual root directory
		auto root = fs::FileManager::createRandomVirtualDirectory();

		// Create subdirectories and files
		auto sub_dir1 = base::valueOrPanic(root.createSubDirectory("subDir1"));
		auto sub_dir2 = base::valueOrPanic(root.createSubDirectory("subDir2"));
		auto file1    = base::valueOrPanic(root.createSubFile("File1 content", "file1.txt"));
		auto file4    = base::valueOrPanic(sub_dir1.createSubFile("File2 content", "subDir1.dk"));
		auto file2    = base::valueOrPanic(sub_dir1.createSubFile("File2 content", "file2.txt"));
		auto file3    = base::valueOrPanic(sub_dir2.createSubFile("File2 content", "subDir2.dk"));

		// Create ModuleTree from the virtual root directory
		auto mt = StandardModuleTreeBuilder::create(root, base::StrID("virtual_package_id1312"));

		// Test root module name
		ASSERT_EQUAL(root.name(), mt->getName().strView());

		// Test submodules (directories)
		ASSERT_TRUE(hasSubmodule(submodulesOf(mt), base::StrID("subDir1")));
		ASSERT_TRUE(hasSubmodule(submodulesOf(mt), base::StrID("subDir2")));

		// Test files in root (should be in other files or source files)
		bool found_file1 = false;
		for (const auto& [ext, files]: otherFilesOf(mt)) {
			for (const auto& file: files) {
				if (file.name() == "file1.txt") {
					ASSERT_EQUAL("File1 content", base::valueOrPanic(file.getContent()).view());
					found_file1 = true;
				}
			}
		}
		ASSERT_TRUE(found_file1);

		// Test files in subDir1
		auto sub1        = getSubmodule(submodulesOf(mt), base::StrID("subDir1"));
		bool found_file2 = false;
		for (const auto& [ext, files]: otherFilesOf(getRef(sub1))) {
			for (const auto& file: files) {
				if (file.name() == "file2.txt") {
					ASSERT_EQUAL("File2 content", base::valueOrPanic(file.getContent()).view());
					found_file2 = true;
				}
			}
		}
		ASSERT_TRUE(found_file2);

		// Test prettyPrint() (just check output contains expected names)
		auto tree_representation = mt->prettyPrint();
		ASSERT_TRUE(tree_representation.find("subDir1") != std::string::npos);
		ASSERT_TRUE(tree_representation.find("file1.txt") != std::string::npos);
	}

	void testModuleTreeModifierVariants() {
		// Create a virtual root directory and files for testing
		auto root_dir = fs::FileManager::createRandomVirtualDirectory();
		auto file1    = base::valueOrPanic(root_dir.createSubFile("main content", "main.dk"));
		auto file2    = base::valueOrPanic(root_dir.createSubFile("src content", "src1.duck"));
		auto file3    = base::valueOrPanic(root_dir.createSubFile("other content", "other.txt"));
		auto file4    = base::valueOrPanic(root_dir.createSubFile("other2 content", "other2.md"));

		// Build initial module tree
		auto mt
			= StandardModuleTreeBuilder::create(root_dir, base::StrID("modifier_test_package_id65"));
		// Test addSourceFile


		// Test setMainSourceFile (remove first if exists)
		if (mt->hasMainSourceFile()) {
			StandardModuleTreeModifier::removeMainSourceFile(mt);
			ASSERT_EQUAL(false, mt->hasMainSourceFile());
		}
		auto new_main = base::valueOrPanic(root_dir.createSubFile("main2", "main2.dk"));
		StandardModuleTreeModifier::setMainSourceFile(mt, new_main);
		ASSERT_EQUAL("main2.dk", getRef(mt->getMainSourceFile())->getFileIllegalAccess().name());

		// Test removeMainSourceFile explicitly
		StandardModuleTreeModifier::removeMainSourceFile(mt);
		ASSERT_EQUAL(false, mt->hasMainSourceFile());

		// Test addOtherFile
		auto other_file = base::valueOrPanic(root_dir.createSubFile("other3", "other3.txt"));
		StandardModuleTreeModifier::addOtherFile(mt, other_file);
		bool found_other3 = false;
		for (auto& f: otherFilesOf(mt)[base::StrID(".txt")])
			if (f.name() == "other3.txt") found_other3 = true;
		ASSERT_TRUE(found_other3);

		// Test removeOtherFile
		StandardModuleTreeModifier::removeOtherFile(mt, other_file);
		bool still_other3 = false;
		for (auto& f: otherFilesOf(mt)[base::StrID(".txt")])
			if (f.name() == "other3.txt") still_other3 = true;
		ASSERT_EQUAL(false, still_other3);

		// Test addSubmodule and setParent/removeParent
		auto sub_dir = base::valueOrPanic(root_dir.createSubDirectory("submod"));
		auto sub_mod
			= StandardModuleTreeBuilder::create(sub_dir, base::StrID("modifier_test_package_id65"));
		StandardModuleTreeModifier::addSubmodule(mt, sub_mod);
		ASSERT_TRUE(hasSubmodule(submodulesOf(mt), sub_mod->getName()));
		// Remove parent
		StandardModuleTreeModifier::removeParent(sub_mod);
		ASSERT_NO_VALUE(sub_mod->getParentModule());
		// Set parent again
		StandardModuleTreeModifier::setParent(sub_mod, mt);
		ASSERT_EQUAL(mt, getRef(sub_mod->getParentModule().value()));

		// Test removeModule
		StandardModuleTreeModifier::removeSingleModule(sub_mod);
		ASSERT_EQUAL(false, hasSubmodule(submodulesOf(mt), base::StrID("submod")));

		// Test fileModified (should not throw)
		// auto src_file
		// 	= mt->getSourceFiles().empty() ? new_src : mt->getSourceFiles().front();
		// StandardModuleTreeModifier::fileModified(src_file);

		// Test removeModule with a module that has main source file
		{
			// Use unique variable names to avoid shadowing
			auto removable_sub_dir = base::valueOrPanic(root_dir.createSubDirectory("removable"));
			auto removable_main_file
				= base::valueOrPanic(removable_sub_dir.createSubFile("main", "removable.dk"));
			auto removable_sub_mod = StandardModuleTreeBuilder::create(
				removable_sub_dir, base::StrID("modifier_test_package_id65")
			);

			// Add as submodule
			StandardModuleTreeModifier::addSubmodule(mt, removable_sub_mod);
			ASSERT_TRUE(hasSubmodule(submodulesOf(mt), removable_sub_mod->getName()));

			// Check that main file exists in SourceFile::file_map
			ASSERT_TRUE(removable_sub_mod->hasMainSourceFile());
			auto removable_main_id = removable_sub_mod->getMainSourceFile();
			ASSERT_TRUE(
				getRef(removable_main_id)->getModule().illegalAccess().getID()
				== removable_sub_mod->getModuleID()
			);

			// Remove the submodule
			StandardModuleTreeModifier::removeSingleModule(removable_sub_mod);
			ASSERT_EQUAL(false, hasSubmodule(submodulesOf(mt), base::StrID("removable")));
		}

		{
			// Test changePackageID
			root_dir = fs::FileManager::createRandomVirtualDirectory();
			auto root_mod
				= StandardModuleTreeBuilder::create(root_dir, base::StrID("original_package_id"));
			sub_dir = base::valueOrPanic(root_dir.createSubDirectory("submod"));
			sub_mod
				= StandardModuleTreeBuilder::create(sub_dir, base::StrID("original_package_id"));
			StandardModuleTreeModifier::addSubmodule(root_mod, sub_mod);

			// Attempt to change package ID for non-root module (should throw)
			bool exception_thrown = false;
			try {
				StandardModuleTreeModifier::changePackageID(sub_mod, base::StrID("new_package_id"));
			} catch (const std::exception&) { exception_thrown = true; }
			ASSERT_TRUE(exception_thrown);

			// std::cout << root_mod->getParentModule().value()->getName().strView() << '\n';
			//  Change package ID for root module
			StandardModuleTreeModifier::changePackageID(root_mod, base::StrID("new_package_id"));
			ASSERT_EQUAL("new_package_id", root_mod->getPackage().illegalAccess().getID().strView());
			ASSERT_EQUAL("new_package_id", sub_mod->getPackage().illegalAccess().getID().strView());
		}
	}

	void testModuleRemovalOperations() {
		std::vector<fs::File> cleanup_files;

		auto root_builder = StandardModuleTreeBuilder::create();
		root_builder->setName(base::StrID("removal_root"));
		root_builder->setPackageID(base::StrID("removal_pkg"));
		auto root_main = fs::FileManager::createRandomVirtualFile("fn root() {}");
		cleanup_files.push_back(root_main);
		root_builder->setMainSourceFile(root_main);
		auto root = root_builder->finalize();

		auto child_builder = StandardModuleTreeBuilder::create();
		child_builder->setName(base::StrID("removal_child"));
		child_builder->setPackageID(base::StrID("removal_pkg"));
		auto child_main = fs::FileManager::createRandomVirtualFile("fn child() {}");
		cleanup_files.push_back(child_main);
		child_builder->setMainSourceFile(child_main);
		auto child = child_builder->finalize();

		auto grand_child_builder = StandardModuleTreeBuilder::create();
		grand_child_builder->setName(base::StrID("removal_grand"));
		grand_child_builder->setPackageID(base::StrID("removal_pkg"));
		auto grand_main = fs::FileManager::createRandomVirtualFile("fn grand() {}");
		cleanup_files.push_back(grand_main);
		grand_child_builder->setMainSourceFile(grand_main);
		auto grand_child = grand_child_builder->finalize();

		StandardModuleTreeModifier::addSubmodule(child, grand_child);
		StandardModuleTreeModifier::addSubmodule(root, child);

		ASSERT_TRUE(hasSubmodule(submodulesOf(root), base::StrID("removal_child")));
		auto child_id       = child->getModuleID();
		auto grand_child_id = grand_child->getModuleID();

		StandardModuleTreeModifier::removeSingleModule(child);

		ASSERT_TRUE(hasSubmodule(submodulesOf(root), base::StrID("removal_grand")));
		ASSERT_EQUAL(false, hasSubmodule(submodulesOf(root), base::StrID("removal_child")));
		auto promoted = getSubmodule(submodulesOf(root), base::StrID("removal_grand"));
		ASSERT_HAS_VALUE(getRef(promoted)->getParentModule());
		ASSERT_EQUAL(
			root->getModuleID(), getRef(getRef(promoted)->getParentModule().value())->getModuleID()
		);

		IF_BUILD_TYPE_DEV(assertThrows<base::Panic>(
							  [&]() { std::ignore = GetModuleID_Functor::get(child_id); },
							  "Dangling ModuleTree should panic after removeModule"
		);)

		auto grand_ref = GetModuleID_Functor::get(grand_child_id);
		ASSERT_EQUAL(base::StrID("removal_grand"), grand_ref->getName());
		for (auto& file: cleanup_files) std::ignore = fs::FileManager::deleteFile(file);
	}

	void testModuleRecursiveRemoval() {
		std::vector<fs::File> cleanup_files;

		auto root_builder = StandardModuleTreeBuilder::create();
		root_builder->setName(base::StrID("recursive_root"));
		root_builder->setPackageID(base::StrID("recursive_pkg"));
		auto root_main = fs::FileManager::createRandomVirtualFile("fn root() {}");
		cleanup_files.push_back(root_main);
		root_builder->setMainSourceFile(root_main);
		auto root = root_builder->finalize();

		auto child_builder = StandardModuleTreeBuilder::create();
		child_builder->setName(base::StrID("recursive_child"));
		child_builder->setPackageID(base::StrID("recursive_pkg"));
		auto child_main = fs::FileManager::createRandomVirtualFile("fn child() {}");
		cleanup_files.push_back(child_main);
		child_builder->setMainSourceFile(child_main);
		auto child = child_builder->finalize();

		auto grand_child_builder = StandardModuleTreeBuilder::create();
		grand_child_builder->setName(base::StrID("recursive_grand"));
		grand_child_builder->setPackageID(base::StrID("recursive_pkg"));
		auto grand_main = fs::FileManager::createRandomVirtualFile("fn grand() {}");
		cleanup_files.push_back(grand_main);
		grand_child_builder->setMainSourceFile(grand_main);
		auto grand_child = grand_child_builder->finalize();

		StandardModuleTreeModifier::addSubmodule(child, grand_child);
		StandardModuleTreeModifier::addSubmodule(root, child);

		auto child_id       = child->getModuleID();
		auto grand_child_id = grand_child->getModuleID();

		StandardModuleTreeModifier::removeModuleRecursive(child);

		ASSERT_EQUAL(false, hasSubmodule(submodulesOf(root), base::StrID("recursive_child")));
		ASSERT_TRUE(submodulesOf(root).empty());

		IF_BUILD_TYPE_DEV(assertThrows<base::Panic>(
							  [&]() { std::ignore = GetModuleID_Functor::get(child_id); },
							  "Dangling ModuleTree should panic after removeModuleRecursive"
		);
		                  assertThrows<base::Panic>(
							  [&]() { std::ignore = GetModuleID_Functor::get(grand_child_id); },
							  "Recursive removal should also invalidate grandchildren"
						  );)
		for (auto& file: cleanup_files) std::ignore = fs::FileManager::deleteFile(file);
	}

	void testManualModuleTreeBuilder() {
		// Manually build a module tree using ModuleTreeBuilder (not from filesystem)
		auto builder = StandardModuleTreeBuilder::create();

		// Set name
		builder->setName(base::StrID("manual_mod"));
		builder->setPackageID(base::StrID("manual_package_id456"));

		// Create virtual files
		auto root_dir   = fs::FileManager::createRandomVirtualDirectory();
		auto main_file  = base::valueOrPanic(root_dir.createSubFile("main", "manual_mod.dk"));
		auto other_file = base::valueOrPanic(root_dir.createSubFile("other", "other.txt"));

		// Set main source file
		builder->setMainSourceFile(main_file);
		// Add other file
		builder->addOtherFile(other_file);

		// Add submodule
		auto sub_dir     = base::valueOrPanic(root_dir.createSubDirectory("subdir"));
		auto sub_builder = StandardModuleTreeBuilder::create();
		sub_builder->setPackageID(base::StrID("manual_package_id456"));
		sub_builder->setName(base::StrID("subdir"));
		auto sub_main = base::valueOrPanic(sub_dir.createSubFile("submain", "subdir.dk"));
		sub_builder->setMainSourceFile(sub_main);

		// Test isValid before finalize
		ASSERT_TRUE(!builder->isFinalized());
		ASSERT_TRUE(!sub_builder->isFinalized());

		auto sub_mod = sub_builder->finalize();
		ASSERT_EQUAL(false, !sub_builder->isFinalized());

		builder->addSubmodule(sub_mod);

		// Test setParent
		auto parent_builder = StandardModuleTreeBuilder::create();
		parent_builder->setName(base::StrID("parent_mod"));
		parent_builder->setPackageID(base::StrID("manual_package_id456"));
		auto parent_file = base::valueOrPanic(root_dir.createSubFile("parent", "parent_mod.dk"));
		parent_builder->setMainSourceFile(parent_file);
		auto parent_mod = parent_builder->finalize();
		builder->setParent(parent_mod);

		// Finalize
		auto mt = builder->finalize();
		ASSERT_EQUAL(false, !builder->isFinalized());

		// Check structure
		ASSERT_EQUAL("manual_mod", mt->getName().strView());
		ASSERT_TRUE(mt->hasMainSourceFile());
		ASSERT_TRUE(hasSubmodule(submodulesOf(parent_mod), mt->getName()));
		ASSERT_EQUAL(1, otherFilesOf(mt).size());
		ASSERT_EQUAL(1, submodulesOf(mt).size());
		ASSERT_EQUAL(
			"subdir",
			getRef(getSubmodule(submodulesOf(mt), base::StrID("subdir")))->getName().strView()
		);
		ASSERT_TRUE(
			getRef(getSubmodule(submodulesOf(mt), base::StrID("subdir")))->hasMainSourceFile()
		);
		// Check parent
		ASSERT_HAS_VALUE(mt->getParentModule());
		ASSERT_EQUAL("parent_mod", getRef(mt->getParentModule().value())->getName().strView());
	}

	void testModuleLoop() {
		auto root = fs::FileManager::createRandomVirtualDirectory();
		auto md1  = base::valueOrPanic(root.createSubDirectory("md1"));
		base::valueOrPanic(md1.createSubFile("main1", "md1.dk"));
		auto md2 = base::valueOrPanic(root.createSubDirectory("md2"));
		base::valueOrPanic(md2.createSubFile("main2", "md2.dk"));

		auto mt1 = StandardModuleTreeBuilder::create(md1, base::StrID("md1_package_id"));
		auto mt2 = StandardModuleTreeBuilder::create(md2, base::StrID("md1_package_id"));

		StandardModuleTreeModifier::setParent(mt1, mt2);
		bool exception_thrown = false;
		try {
			StandardModuleTreeModifier::setParent(mt2, mt1);
		} catch (const std::exception& e) { exception_thrown = true; }
		ASSERT_TRUE(exception_thrown);
	}

	/**
	 * @brief Returns the chain of a script, in order: the source text of each chain module.
	 */
	std::vector<std::string> chainSourcesOf(base::Ref<ModuleTree> script) {
		std::vector<std::string> sources;
		auto                     children = script->collectChildrenModules();
		while (!children.empty()) {
			ASSERT_EQUAL(1, children.size());
			auto node = children.at(0);
			ASSERT_EQUAL(ModuleKind::ReplChain, node->getKind());
			sources.push_back(
				base::valueOrPanic(
					getRef(node->getMainSourceFile())->getFileIllegalAccess().getContent()
				)
					.view()
					.stdString()
			);
			children = node->collectChildrenModules();
		}
		return sources;
	}

	void testScriptFileInDirectory() {
		auto root = fs::FileManager::createRandomVirtualDirectory();
		std::ignore
			= base::valueOrPanic(root.createSubFile("fun main() = {}", root.name() + ".dk"));
		std::ignore = base::valueOrPanic(
			root.createSubFile("var x: i32 = 1;\nfun foo() = x;\nfoo();\n", "my_script.dks")
		);

		auto mt = StandardModuleTreeBuilder::create(root, base::StrID("script_package_id"));

		// The script is a submodule of the directory module, not an other file.
		ASSERT_TRUE(hasSubmodule(submodulesOf(mt), base::StrID("my_script")));
		for (const auto& [ext, files]: otherFilesOf(mt))
			for (const auto& file: files) ASSERT_TRUE(file.name() != "my_script.dks");
		auto script = getRef(getSubmodule(submodulesOf(mt), base::StrID("my_script")));
		ASSERT_EQUAL(ModuleKind::Script, script->getKind());
		ASSERT_EQUAL(script->getParentModule()->illegalAccess().getID(), mt->getModuleID());

		// One chain module per top-level statement, in source order.
		const std::vector<std::string> expected{ "var x: i32 = 1;", "fun foo() = x;", "foo();" };
		const auto                     actual = chainSourcesOf(script);
		ASSERT_EQUAL(expected.size(), actual.size());
		for (usize i = 0; i < expected.size(); i++) ASSERT_EQUAL(expected.at(i), actual.at(i));
	}

	void testScriptFileWithParseError() {
		auto root   = fs::FileManager::createRandomVirtualDirectory();
		std::ignore = base::valueOrPanic(root.createSubFile("", root.name() + ".dk"));
		std::ignore = base::valueOrPanic(root.createSubFile("{\nfun broken() = {", "broken.dks"));

		// A script that does not parse is not supported in a package yet.
		bool exception_thrown = false;
		try {
			std::ignore = StandardModuleTreeBuilder::create(root, base::StrID("broken_package_id"));
		} catch (const base::NotYetImplemented&) { exception_thrown = true; }
		ASSERT_TRUE(exception_thrown);
	}

	void testEmptyScriptFile() {
		auto root   = fs::FileManager::createRandomVirtualDirectory();
		std::ignore = base::valueOrPanic(root.createSubFile("", root.name() + ".dk"));
		std::ignore = base::valueOrPanic(root.createSubFile("", "empty.dks"));

		auto mt     = StandardModuleTreeBuilder::create(root, base::StrID("empty_package_id"));
		auto script = getRef(getSubmodule(submodulesOf(mt), base::StrID("empty")));
		ASSERT_EQUAL(ModuleKind::Script, script->getKind());
		ASSERT_EQUAL(0, script->collectChildrenModules().size());
	}

	void testReplChainParentStructure() {
		const auto package_id = base::StrID("repl_chain_package_id");

		auto root_builder = StandardModuleTreeBuilder::create();
		root_builder->setName(base::StrID("root"));
		root_builder->setPackageID(package_id);
		root_builder->setMainSourceFile(fs::FileManager::createRandomVirtualFile("", ".dk"));
		auto root = root_builder->finalize();

		// A script is a submodule of a standard module.
		auto script_builder = ScriptModuleTreeBuilder::create();
		script_builder->setName(base::StrID("script"));
		script_builder->setPackageID(package_id);
		script_builder->setParent(root);
		auto script = script_builder->finalize();
		ASSERT_EQUAL(script->getKind(), ModuleKind::Script);
		ASSERT_EQUAL(script->getParentModule()->illegalAccess().getID(), root->getModuleID());
		ASSERT_EQUAL(
			root->as<StandardModuleTreeNode>()
				->getSubmoduleByName(base::StrID("script"))
				.illegalAccess()
				->illegalAccess()
				.getID(),
			script->getModuleID()
		);

		const auto make_node = [&](std::string_view name, base::Ref<ModuleTree> parent) {
			auto builder = SyntheticReplChainModuleTreeBuilder::create();
			builder->setName(base::StrID(name));
			builder->setPackageID(package_id);
			builder->setSyntheticSourceFile(fs::FileManager::createRandomVirtualFile("1;"));
			builder->setParent(parent);
			return builder->finalize();
		};

		// The first chain node hangs below the script, the next ones below the previous node.
		auto first  = make_node("first", script);
		auto second = make_node("second", first);
		ASSERT_EQUAL(first->getParentModule()->illegalAccess().getID(), script->getModuleID());
		ASSERT_EQUAL(second->getParentModule()->illegalAccess().getID(), first->getModuleID());
		const auto parent_of = [](const auto& node) {
			return query::entryPoint<QueryParentModule>(node->getModuleID()).value();
		};
		ASSERT_EQUAL(parent_of(first), script->getModuleID());
		ASSERT_EQUAL(parent_of(second), first->getModuleID());

		// Only standard modules have submodules. Recursive walkers that reach a script or a
		// chain node get no submodules instead of a panic, and follow the child modules instead.
		ASSERT_EQUAL(1, query::entryPoint<QuerySubmodules>(root->getModuleID())->size());
		ASSERT_EQUAL(0, query::entryPoint<QuerySubmodules>(script->getModuleID())->size());
		ASSERT_EQUAL(0, query::entryPoint<QuerySubmodules>(first->getModuleID())->size());
		ASSERT_EQUAL(0, script->getSubmoduleCount());
		ASSERT_EQUAL(1, script->collectChildrenModules().size());
		ASSERT_EQUAL(first->getModuleID(), script->collectChildrenModules().at(0)->getModuleID());
		ASSERT_EQUAL(second->getModuleID(), first->collectChildrenModules().at(0)->getModuleID());
		ASSERT_EQUAL(0, second->collectChildrenModules().size());

		// Chains are linear: a node that already has a REPL child cannot get a second one.
		bool exception_thrown = false;
		try {
			std::ignore = make_node("second_again", first);
		} catch (const std::exception&) { exception_thrown = true; }
		ASSERT_TRUE(exception_thrown);

		// A chain node cannot be the parent of a standard module.
		exception_thrown = false;
		try {
			auto builder = StandardModuleTreeBuilder::create();
			builder->setParent(first);
		} catch (const std::exception&) { exception_thrown = true; }
		ASSERT_TRUE(exception_thrown);

		// Detaching the last node lets the chain continue from its parent.
		ModuleTreeModifierCommon::removeParent(second);
		ASSERT_NO_VALUE(second->getParentModule());
		auto third = make_node("third", first);
		ASSERT_EQUAL(third->getParentModule()->illegalAccess().getID(), first->getModuleID());

		// Removing the script removes its whole chain and unlinks it from the root.
		ModuleTreeModifierCommon::removeModuleRecursive(script);
		ASSERT_NO_VALUE(root->as<StandardModuleTreeNode>()
		                    ->getSubmoduleByName(base::StrID("script"))
		                    .illegalAccess());
	}

	void testReplChainKindSpecificHash() {
		const auto package_id = base::StrID("repl_chain_hash_package_id");

		const auto make_node = [&](base::Ref<ModuleTree> parent) {
			auto builder = SyntheticReplChainModuleTreeBuilder::create();
			builder->setName(base::StrID("stmt"));
			builder->setPackageID(package_id);
			builder->setSyntheticSourceFile(fs::FileManager::createRandomVirtualFile("1;"));
			builder->setParent(parent);
			return builder->finalize();
		};

		// Two chain heads with the same name and package: a script and a chain node.
		auto script_builder = ScriptModuleTreeBuilder::create();
		script_builder->setName(base::StrID("head"));
		script_builder->setPackageID(package_id);
		auto script_head = script_builder->finalize();

		auto chain_builder = SyntheticReplChainModuleTreeBuilder::create();
		chain_builder->setName(base::StrID("head"));
		chain_builder->setPackageID(package_id);
		chain_builder->setSyntheticSourceFile(fs::FileManager::createRandomVirtualFile("1;"));
		auto chain_head = chain_builder->finalize();

		auto below_script = make_node(script_head);
		auto below_chain  = make_node(chain_head);

		// Same logical path, but only one of them has a REPL module parent, so the module
		// hashes (and so the module identities) must differ.
		ASSERT_TRUE(
			ModuleTree::getPathComponentHash(below_script->getModuleID()).hash
			== ModuleTree::getPathComponentHash(below_chain->getModuleID()).hash
		);
		ASSERT_TRUE(
			ModuleTree::getModuleHash(below_script->getModuleID())
			!= ModuleTree::getModuleHash(below_chain->getModuleID())
		);

		// Script and REPL chain modules are not standard modules, so they have no submodules:
		// casting them to a standard module panics.
		IF_BUILD_TYPE_DEV(assertThrows<base::Panic>(
							  [&]() { std::ignore = below_chain->as<StandardModuleTreeNode>(); },
							  "A REPL chain module is not a standard module"
		);)
		IF_BUILD_TYPE_DEV(assertThrows<base::Panic>(
							  [&]() { std::ignore = script_head->as<StandardModuleTreeNode>(); },
							  "A script module is not a standard module"
		);)
	}

	void testComponentHash() {
		// Create virtual directory with main module and two submodules
		auto random = fs::FileManager::createRandomVirtualDirectory();
		auto root   = base::valueOrPanic(random.createSubDirectory("root"));
		base::valueOrPanic(root.createSubFile("root", "root.dk"));

		auto sd1 = base::valueOrPanic(root.createSubDirectory("sub1"));
		base::valueOrPanic(sd1.createSubFile("sub1 main", "sub1.dk"));
		auto sd2 = base::valueOrPanic(root.createSubDirectory("sub2"));
		base::valueOrPanic(sd2.createSubFile("sub2 main", "sub2.dk"));

		base::valueOrPanic(sd1.createSubFile("subsub main", "subsub.dk"));

		// Build two module trees from the same virtual directory and compare component hashes
		auto mt1 = StandardModuleTreeBuilder::create(root, base::StrID("root_package_id11e3"));
		auto mt2 = StandardModuleTreeBuilder::create(root, base::StrID("root_package_id11e4"));

#if defined(BUILD_TYPE_DEV)
		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(mt1->getModuleID()).elements()
		     == std::vector<std::string>{ "root_package_id11e3", "root" })
		);
		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(mt2->getModuleID()).elements()
		     == std::vector<std::string>{ "root_package_id11e4", "root" })
		);
#endif
		ASSERT_TRUE(
			ModuleTree::getPathComponentHash(mt1->getModuleID()).hash
			!= ModuleTree::getPathComponentHash(mt2->getModuleID()).hash
		);

		// Ensure submodule hashes differ from parent and from each other
		auto sub1   = getSubmodule(submodulesOf(mt1), base::StrID("sub1"));
		auto sub2   = getSubmodule(submodulesOf(mt1), base::StrID("sub2"));
		auto subsub = getSubmodule(submodulesOf(getRef(sub1)), base::StrID("subsub"));

#if defined(BUILD_TYPE_DEV)
		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(getRef(sub1)->getModuleID()).elements()
		     == std::vector<std::string>{ "root_package_id11e3", "root", "sub1" })
		);
		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(getRef(sub2)->getModuleID()).elements()
		     == std::vector<std::string>{ "root_package_id11e3", "root", "sub2" })
		);
		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(getRef(subsub)->getModuleID()).elements()
		     == std::vector<std::string>{ "root_package_id11e3", "root", "sub1", "subsub" })
		);
#endif

		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(getRef(sub1)->getModuleID()).hash
		     != ModuleTree::getPathComponentHash(mt1->getModuleID()).hash)
		);
		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(getRef(sub1)->getModuleID()).hash
		     != ModuleTree::getPathComponentHash(getRef(sub2)->getModuleID()).hash)
		);
		ASSERT_TRUE(
			(ModuleTree::getPathComponentHash(getRef(subsub)->getModuleID()).hash
		     != ModuleTree::getPathComponentHash(getRef(sub1)->getModuleID()).hash)
		);

		StandardModuleTreeModifier::removeParent(getRef(sub1));

		IF_BUILD_TYPE_DEV({
			ASSERT_TRUE(
				(ModuleTree::getPathComponentHash(getRef(subsub)->getModuleID()).elements()
			     == std::vector<std::string>{ "root_package_id11e3", "sub1", "subsub" })
			);
			StandardModuleTreeModifier::setParent(mt1, getRef(subsub));
			ASSERT_TRUE(
				(ModuleTree::getPathComponentHash(getRef(sub2)->getModuleID()).elements()
			     == std::vector<std::string>{ "root_package_id11e3",
			                                  "sub1",
			                                  "subsub",
			                                  "root",
			                                  "sub2" })
			);
			ASSERT_TRUE(
				(ModuleTree::getPathComponentHash(mt2->getModuleID()).elements()
			     == std::vector<std::string>{ "root_package_id11e4", "root" })
			);
		});
	}
};

TESTER_COMMON_MAIN("/src/compiler/core/frontend/module_tree/tests/");
