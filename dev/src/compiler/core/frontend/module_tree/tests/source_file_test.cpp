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
#include <frontend/module_tree/source_file.hpp>

#include <base/config/build_type.hpp>
#include <base/except/exceptions.hpp>

#include <filesystem/file.hpp>
#include <hashing/add_to_hash.hpp>
#include <tester/tester.hpp>

using namespace compiler::frontend;

class SourceFileTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS SourceFileTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(testSourceFileCreation);
		TESTER_ADD_TEST(testSourceFileProperties);
		TESTER_ADD_TEST(testPSTGeneration);
		TESTER_ADD_TEST(testContentCaching);
		TESTER_ADD_TEST(testHashGeneration);
		TESTER_ADD_TEST(testComponentHashComputation);
		TESTER_ADD_TEST(testMultipleSourceFiles);
		TESTER_ADD_TEST(testFileModifiedUpdatesContent);
		TESTER_ADD_TEST(testGetSourceFilesFromFile);
		TESTER_ADD_TEST(testSourceFileRemovalClearsLookups);
		TESTER_ADD_TEST(testSourceFileDanglingReferenceDetection);
	}

protected:
	void beforeAll() override { ::compiler::frontend::use_module_modifier_remove = true; }

private:
	void testSourceFileCreation() {
		// Create a temporary file for testing
		auto temp_file = base::valueOrPanic(
			fs::FileManager::createRandomTempFile("fn main() { println(\"Hello World\"); }")
		);
		auto dummy_module = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();

		// Create SourceFile
		auto source_file = SourceFile::create(temp_file, dummy_module);

		// Test basic properties
		ASSERT_EQUAL(
			temp_file.getFilePath().native(),
			source_file->getFileIllegalAccess().getFilePath().native()
		);
		ASSERT_EQUAL(dummy_module->getModuleID(), source_file->getModule().illegalAccess().getID());
		// Cleanup
		std::ignore = fs::FileManager::deleteFile(temp_file);
	}

	void testSourceFileProperties() {
		// Create test file with specific content
		auto test_content = "struct Point { x: i32, y: i32 }";
		auto temp_file    = base::valueOrPanic(fs::FileManager::createRandomTempFile(test_content));
		auto dummy_module = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();

		auto source_file = SourceFile::create(temp_file, dummy_module);

		// Test file properties
		assertTrue(source_file->getFileIllegalAccess().isFile(), "Should be recognized as file");
		assertTrue(
			!source_file->getFileIllegalAccess().isDirectory(),
			"Should not be recognized as directory"
		);
		ASSERT_EQUAL(
			test_content,
			base::valueOrPanic(source_file->getFileIllegalAccess().getContent()).view().stringView()
		);

		// Test FileID uniqueness
		auto another_source_file = SourceFile::create(temp_file, dummy_module);
		assertTrue(source_file != another_source_file, "SourceFiles should be different");

		// Cleanup
		std::ignore = fs::FileManager::deleteFile(temp_file);
	}

	void testPSTGeneration() {
		// Create test file with valid syntax
		auto test_content = "fn test() { return 42; }";
		auto temp_file    = base::valueOrPanic(fs::FileManager::createRandomTempFile(test_content));
		auto dummy_module = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();

		auto source_file = SourceFile::create(temp_file, dummy_module);

		// Get PST - this should trigger parsing
		source_file->getPST();

		// Cleanup
		std::ignore = fs::FileManager::deleteFile(temp_file);
	}

	void testContentCaching() {
		// Create test files
		auto content1 = "fn function1() {}";
		auto content2 = "fn function2() {}";

		auto temp_file1 = base::valueOrPanic(fs::FileManager::createRandomTempFile(content1));
		auto temp_file2 = base::valueOrPanic(fs::FileManager::createRandomTempFile(content2));

		auto dummy_module = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();

		try {
			// Test basic file content first
			auto basic_content1 = temp_file1.getContent();

			// Create SourceFile objects - this will cache the content
			auto source_file1 = SourceFile::create(temp_file1, dummy_module);
			auto source_file2 = SourceFile::create(temp_file2, dummy_module);

			// Test getCachedContentIllegalAccess() on SourceFile objects
			auto cached_content1 = source_file1->getCachedContentIllegalAccess();
			auto cached_content2 = source_file2->getCachedContentIllegalAccess();

			ASSERT_EQUAL(content1, cached_content1.view().stringView());
			ASSERT_EQUAL(content2, cached_content2.view().stringView());

			// Test that content is actually cached (call again)
			auto cached_content1_again = source_file1->getCachedContentIllegalAccess();
			ASSERT_EQUAL(content1, cached_content1_again.view().stringView());

			// Test with same file path - create new SourceFile with same path
			auto same_file_source    = SourceFile::create(temp_file1, dummy_module);
			auto cached_content_same = same_file_source->getCachedContentIllegalAccess();
			ASSERT_EQUAL(content1, cached_content_same.view().stringView());

		} catch (const std::exception& e) {
			// Cleanup before re-throwing
			std::ignore = fs::FileManager::deleteFile(temp_file1);
			std::ignore = fs::FileManager::deleteFile(temp_file2);
			throw;
		}

		// Cleanup
		std::ignore = fs::FileManager::deleteFile(temp_file1);
		std::ignore = fs::FileManager::deleteFile(temp_file2);
	}

	void testHashGeneration() {
		// Create test files
		auto temp_file1   = base::valueOrPanic(fs::FileManager::createRandomTempFile("content1"));
		auto temp_file2   = base::valueOrPanic(fs::FileManager::createRandomTempFile("content2"));
		auto dummy_module = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();

		auto source_file1 = SourceFile::create(temp_file1, dummy_module);
		auto source_file2 = SourceFile::create(temp_file2, dummy_module);

		// Test hash generation
		auto hash1 = source_file1->getFileID().queryUnstablePerfectHash();
		auto hash2 = source_file2->getFileID().queryUnstablePerfectHash();

		// Hashes should be different for different files
		assertTrue(hash1 != hash2, "Hashes should be different for different files");

		// Same file should return same hash
		auto hash1_again = source_file1->getFileID().queryUnstablePerfectHash();
		ASSERT_EQUAL(hash1, hash1_again);

		auto source_file1_copy = SourceFile::create(temp_file1, dummy_module);
		auto hash1_copy        = source_file1_copy->getFileID().queryUnstablePerfectHash();
		ASSERT_EQUAL(hash1_copy, hash1);
		ASSERT_EQUAL(source_file1_copy->getFileID(), source_file1->getFileID());

		// Cleanup
		std::ignore = fs::FileManager::deleteFile(temp_file1);
		std::ignore = fs::FileManager::deleteFile(temp_file2);
	}

	void testMultipleSourceFiles() {
		// Test working with multiple source files
		std::vector<fs::File>        temp_files;
		std::vector<Ref<SourceFile>> source_files;
		auto dummy_module = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();

		// Create multiple source files
		for (int i = 0; i < 5; ++i) {
			auto content
			    = "fn function" + std::to_string(i) + "() { return " + std::to_string(i) + "; }";
			auto temp_file = base::valueOrPanic(fs::FileManager::createRandomTempFile(content));
			temp_files.push_back(temp_file);
			source_files.push_back(SourceFile::create(temp_file, dummy_module));
		}

		// Test that all files have unique IDs
		std::set<FileID> unique_ids;
		for (const auto& source_file: source_files) {
			auto file_id = source_file->getFileID();
			assertTrue(unique_ids.find(file_id) == unique_ids.end(), "FileIDs should be unique");
			unique_ids.insert(file_id);
		}

		// Test that all files belong to the same module
		for (const auto& source_file: source_files)
			ASSERT_EQUAL(
				dummy_module->getModuleID(), source_file->getModule().illegalAccess().getID()
			);

		// Test PST generation for all files
		for (auto& source_file: source_files) source_file->getPST();

		// Test unique hashes
		std::set<base::Bit256> unique_hashes;
		for (auto& source_file: source_files) {
			auto hash = source_file->getFileID().queryUnstablePerfectHash();
			assertTrue(unique_hashes.find(hash) == unique_hashes.end(), "Hashes should be unique");
			unique_hashes.insert(hash);
		}

		// Cleanup
		for (const auto& temp_file: temp_files)
			std::ignore = fs::FileManager::deleteFile(temp_file);
	}

	void testSourceFileWithDifferentModules() {
		// Test source files belonging to different modules
		auto temp_file
		    = base::valueOrPanic(fs::FileManager::createRandomTempFile("fn shared_function() {}"));

		auto dummy_module1 = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();
		auto dummy_module2 = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();

		auto source_file1 = SourceFile::create(temp_file, dummy_module1);
		auto source_file2 = SourceFile::create(temp_file, dummy_module2);

		// Should have different IDs even with same file path
		assertTrue(
			source_file1->getFileID() != source_file2->getFileID(), "Should have different FileIDs"
		);

		// Should belong to different modules
		ASSERT_EQUAL(
			dummy_module1->getModuleID(), source_file1->getModule().illegalAccess().getID()
		);
		ASSERT_EQUAL(
			dummy_module2->getModuleID(), source_file2->getModule().illegalAccess().getID()
		);
		assertTrue(
			source_file1->getModule().illegalAccess().getID()
		        != source_file2->getModule().illegalAccess().getID(),
			"Should belong to different modules"
		);

		// Should have different hashes
		auto hash1 = source_file1->getFileID().queryUnstablePerfectHash();
		auto hash2 = source_file2->getFileID().queryUnstablePerfectHash();
		assertTrue(hash1 != hash2, "Should have different hashes");

		// Cleanup
		std::ignore = fs::FileManager::deleteFile(temp_file);
	}

	void testFileModifiedUpdatesContent() {
		// Create a temp file and SourceFile
		auto temp_file    = fs::FileManager::createRandomVirtualFile("original content");
		auto dummy_module = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();
		auto source_file  = SourceFile::create(temp_file, dummy_module);

		// Check initial cached content
		ASSERT_EQUAL(
			"original content", source_file->getCachedContentIllegalAccess().view().stringView()
		);

		// Modify file content
		base::valueOrPanic(temp_file.writeToFile("new content"));
		// Call fileModified
		StandardModuleTreeModifier::fileModified(temp_file);

		std::cerr << "After modification, temp_file content: "
		          << base::valueOrPanic(temp_file.getContent()).view().stringView() << '\n';
		std::cerr << "After modification, sourcefile content: "
		          << source_file->getCachedContentIllegalAccess().view().stringView() << '\n';
		// SourceFile should have updated cached content
		ASSERT_EQUAL(
			"new content", source_file->getCachedContentIllegalAccess().view().stringView()
		);

		std::ignore = fs::FileManager::deleteFile(temp_file);
	}

	void testGetSourceFilesFromFile() {
		auto temp_file     = base::valueOrPanic(fs::FileManager::createRandomTempFile("abc"));
		auto dummy_module1 = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();
		auto dummy_module2 = StandardModuleTreeBuilder::createWithRandomPackageID()->finalize();
		// Create two SourceFiles for the same fs::File but different modules
		auto source_file1 = SourceFile::create(temp_file, dummy_module1);
		auto source_file2 = SourceFile::create(temp_file, dummy_module2);
		// Should both be returned by getSourceFilesFromPath
		auto files_vec = SourceFile::getSourceFilesFromPath(temp_file.getFilePath());
		assertTrue(
			std::ranges::find(files_vec, source_file1) != files_vec.end(),
			"source_file1 should be found"
		);
		assertTrue(
			std::ranges::find(files_vec, source_file2) != files_vec.end(),
			"source_file2 should be found"
		);
		std::ignore = fs::FileManager::deleteFile(temp_file);
	}

	void testSourceFileRemovalClearsLookups() {
		std::vector<fs::File> cleanup_files;
		auto                  module_builder = StandardModuleTreeBuilder::create();
		module_builder->setName(base::StrID("sf_removal_mod"));
		module_builder->setPackageID(base::StrID("sf_removal_pkg"));
		auto main_file = fs::FileManager::createRandomVirtualFile("fn main() {}");
		cleanup_files.push_back(main_file);
		module_builder->setMainSourceFile(main_file);
		auto module = module_builder->finalize();

		auto before = SourceFile::getSourceFilesFromPath(main_file.getFilePath());
		ASSERT_EQUAL(1, before.size());

		StandardModuleTreeModifier::removeModuleRecursive(module);
		auto after = SourceFile::getSourceFilesFromPath(main_file.getFilePath());
		ASSERT_TRUE(after.empty());

		for (auto& file: cleanup_files) std::ignore = fs::FileManager::deleteFile(file);
	}

	void testSourceFileDanglingReferenceDetection() {
		std::vector<fs::File> cleanup_files;
		auto                  module_builder = StandardModuleTreeBuilder::create();
		module_builder->setName(base::StrID("sf_dangling_mod"));
		module_builder->setPackageID(base::StrID("sf_dangling_pkg"));
		auto main_file = fs::FileManager::createRandomVirtualFile("fn main() {}");
		cleanup_files.push_back(main_file);
		module_builder->setMainSourceFile(main_file);

		auto module = module_builder->finalize();

		auto file_id = module->getMainSourceFile().illegalAccess();

		StandardModuleTreeModifier::removeModuleRecursive(module);

		IF_BUILD_TYPE_DEV(
			assertThrows<base::Panic>(
				[&]() { std::ignore = GetFileID_Functor::get(file_id.getID()); },
				"Dangling SourceFile should panic after removal"
			);
		)

		for (auto& file: cleanup_files) std::ignore = fs::FileManager::deleteFile(file);
	}

	void testComponentHashComputation() {
		// Prepare virtual directory with named files so stems are controlled
		auto root       = fs::FileManager::createRandomVirtualDirectory();
		auto file_same  = base::valueOrPanic(root.createSubFile("content", "same.duck"));
		auto file_other = base::valueOrPanic(root.createSubFile("content", "other.duck"));

		// Build first module (named "modA")
		auto mod_a_builder = StandardModuleTreeBuilder::createWithRandomPackageID();
		mod_a_builder->setName(base::StrID("modA"));
		auto mod_a_main = base::valueOrPanic(root.createSubFile("mainA", "modA.dk"));
		mod_a_builder->setMainSourceFile(mod_a_main);
		auto mod_a = mod_a_builder->finalize();

		// Build second module (named "modB")
		auto mod_b_builder = StandardModuleTreeBuilder::createWithRandomPackageID();
		mod_b_builder->setName(base::StrID("modB"));
		auto mod_b_main = base::valueOrPanic(root.createSubFile("mainB", "modB.dk"));
		mod_b_builder->setMainSourceFile(mod_b_main);
		auto mod_b = mod_b_builder->finalize();

		// Create SourceFile instances for the same fs::File inside the same module
		auto sf_1 = SourceFile::create(file_same, mod_a);
		auto sf_2 = SourceFile::create(file_same, mod_a);

		// Compute finalized path-hash for each SourceFile by starting from module partial
		// and adding the language-level file name. Do NOT construct ComponentHash manually here.
		{
			// start from module partial hasher
			auto parent_partial = ModuleTree::getPathComponentHash(mod_a->getModuleID()).partial;
			auto hasher1        = parent_partial;
			hashing::addToHash(hasher1, sf_1->getLangFileName());
			auto final_a_1 = hasher1.finalize();

			auto hasher2 = parent_partial;
			hashing::addToHash(hasher2, sf_2->getLangFileName());
			auto final_a_2 = hasher2.finalize();

			// Same file stem in same module -> hashes must match
			ASSERT_EQUAL(final_a_1, final_a_2);

			// Different filename in same module -> different hash
			auto sf_other     = SourceFile::create(file_other, mod_a);
			auto hasher_other = parent_partial;
			hashing::addToHash(hasher_other, sf_other->getLangFileName());
			auto final_a_other = hasher_other.finalize();
			ASSERT_TRUE(final_a_1 != final_a_other);

			// Same file stem but different module -> different hash
			auto parent_b_partial = ModuleTree::getPathComponentHash(mod_b->getModuleID()).partial;
			auto hasher_b         = parent_b_partial;
			hashing::addToHash(hasher_b, sf_1->getLangFileName());
			auto final_b_same = hasher_b.finalize();
			ASSERT_TRUE(final_a_1 != final_b_same);
		}

		// Cleanup virtual files
		std::ignore = fs::FileManager::deleteFile(file_same);
		std::ignore = fs::FileManager::deleteFile(file_other);
	}
};

TESTER_COMMON_MAIN("/src/compiler/core/frontend/module_tree/tests/");
