// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/except/exceptions.hpp>

#include <artifacts/artifacts.hpp>
#include <artifacts/build_id.hpp>
#include <artifacts/typed_data.hpp>
#include <tester/tester.hpp>

#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

constexpr int VALUE = 42;

class ArtifactsTester: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS ArtifactsTester

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(simpleTest);
		TESTER_ADD_TEST(buildIdMismatchWipesArtifacts);
		TESTER_ADD_TEST(folderWithoutBuildIdIsKept);
		TESTER_ADD_TEST(damagedBlobReadsAsEmpty);
	}

private:
	struct SimpleStruct {
		float     x;
		long long z;
		bool      operator==(const SimpleStruct& other) const noexcept = default;
	};

	void simpleTest() {
		fs::File              fs_root_path = fs::FileManager::createRandomTempDirectory();
		std::filesystem::path root         = fs_root_path.getFilePath().getPath();

		const auto b0 = base::StrID("b0");
		const auto b1 = base::StrID("b1");
		const auto f0 = base::StrID("f0");
		const auto s0 = base::StrID("s0");

		SimpleStruct simple_struct{ .x = 10.5, .z = 50 };
		{
			// Create a collection
			artifacts::ArtifactCollection collection(root);

			// Create a simple blob artifact
			auto blob0 = collection.blobArtifactNew(b0);
			artifacts::setData<decltype(VALUE)>(blob0, VALUE);
			ASSERT_TRUE(artifacts::getData<decltype(VALUE)>(blob0).value() == VALUE);

			// Save struct
			auto blob1 = collection.blobArtifactNew(b1);
			artifacts::setData(blob1, simple_struct);

			// Create a file artifact
			auto          file0 = collection.fileArtifactNew(f0);
			std::ofstream file(file0.file.getFilePath().getPath());
			file << "Hello!\n";
			file.close();

			auto sub_collection = collection.subCollectionNew(s0);
			auto sub_blob0      = sub_collection->blobArtifactNew(b0);
			artifacts::setData(sub_blob0, VALUE + 1);

			// Flush the collection before removing the object to save the blobs.
			collection.flush();
		}
		{
			// Restore a collection
			artifacts::ArtifactCollection collection(root);

			ASSERT_TRUE(
				artifacts::getData<decltype(VALUE)>(collection.blobArtifactAtOrNew(b0)).value()
			    == VALUE
			);

			ASSERT_TRUE(
				artifacts::getData<SimpleStruct>(collection.blobArtifactAtOrNew(b1)).value()
			    == simple_struct
			);

			auto          file0 = collection.fileArtifactAt(f0);
			std::ifstream file(file0.file.getFilePath().getPath());
			std::string   data;
			file >> data;
			file.close();
			ASSERT_TRUE(data == "Hello!");

			auto sub = collection.subCollectionAt(s0);
			ASSERT_TRUE(
				artifacts::getData<decltype(VALUE)>(sub->blobArtifactAt(b0)).value() == VALUE + 1
			);
		}
	}

	void damagedBlobReadsAsEmpty() {
		fs::File              fs_root_path = fs::FileManager::createRandomTempDirectory();
		std::filesystem::path root         = fs_root_path.getFilePath().getPath();

		artifacts::ArtifactCollection collection(root);

		// A blob holding a real SimpleStruct still reads back.
		const SimpleStruct simple_struct{ .x = 10.5, .z = 50 };
		auto               good = collection.blobArtifactNew(base::StrID("good"));
		artifacts::setData(good, simple_struct);
		ASSERT_TRUE(artifacts::getData<SimpleStruct>(good).value() == simple_struct);

		// The same bytes, cut in half.
		const auto        view = good.getDataView();
		std::vector<byte> truncated(view.getBegin(), view.getBegin() + (view.size() / 2));
		auto              cut = collection.blobArtifactNew(base::StrID("cut"));
		cut.setData(truncated.data(), truncated.size());
		ASSERT_TRUE(artifacts::getData<SimpleStruct>(cut).empty());

		// A blob far too small to be a SimpleStruct at all.
		const std::array<byte, 2> stub{ byte{ 0xAB }, byte{ 0xCD } };
		auto                      tiny = collection.blobArtifactNew(base::StrID("tiny"));
		tiny.setData(stub.data(), stub.size());
		ASSERT_TRUE(artifacts::getData<SimpleStruct>(tiny).empty());
	}

	void buildIdMismatchWipesArtifacts() {
		fs::File              fs_root_path = fs::FileManager::createRandomTempDirectory();
		std::filesystem::path root         = fs_root_path.getFilePath().getPath();

		// Write a stale build id file.
		{
			std::ofstream out(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
			out << "stale-build-id-that-cannot-match-a-real-sha256";
		}

		// Drop a stray file and a stray sub-directory that should be wiped.
		{
			std::ofstream out(root / "stray_file");
			out << "should be deleted";
		}
		const auto stray_dir = root / "stray_dir";
		std::filesystem::create_directory(stray_dir);
		{
			std::ofstream out(stray_dir / "inside");
			out << "should be deleted";
		}

		// Construct root - should wipe stale contents.
		{
			artifacts::ArtifactCollection collection(root);
			ASSERT_TRUE(!std::filesystem::exists(root / "stray_file"));
			ASSERT_TRUE(!std::filesystem::exists(stray_dir));
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("stray_file")).empty());

			// Flush should (re)write the build id file with the current BUILD_ID.
			collection.flush();
		}

		std::ifstream in(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
		ASSERT_TRUE(in.is_open());
		std::stringstream ss;
		ss << in.rdbuf();
		ASSERT_TRUE(ss.str() == std::string(artifacts::BUILD_ID));
	}

	void folderWithoutBuildIdIsKept() {
		using artifacts::ArtifactCollection;
		fs::File              fs_root_path = fs::FileManager::createRandomTempDirectory();
		std::filesystem::path root         = fs_root_path.getFilePath().getPath();

		// A missing or an empty folder can be used.
		ASSERT_TRUE(ArtifactCollection::checkRootFolder(root / "missing").empty());
		ASSERT_TRUE(ArtifactCollection::checkRootFolder(root).empty());

		// A file, or a folder holding something else, cannot.
		{
			std::ofstream out(root / "user_file");
			out << "must stay";
		}
		ASSERT_TRUE(ArtifactCollection::checkRootFolder(root / "user_file").has_value());
		ASSERT_TRUE(ArtifactCollection::checkRootFolder(root).has_value());

		// The collection refuses such a folder and leaves its contents alone.
		bool refused = false;
		try {
			ArtifactCollection collection(root);
		} catch (const base::LogicError&) { refused = true; }
		ASSERT_TRUE(refused);
		ASSERT_TRUE(std::filesystem::exists(root / "user_file"));
		ASSERT_TRUE(!std::filesystem::exists(root / ArtifactCollection::BUILD_ID_FILE));

		// A folder holding the build id file of an earlier run is accepted.
		{
			std::ofstream out(root / ArtifactCollection::BUILD_ID_FILE);
			out << artifacts::BUILD_ID;
		}
		ASSERT_TRUE(ArtifactCollection::checkRootFolder(root).empty());
		{ ArtifactCollection collection(root); }
		ASSERT_TRUE(std::filesystem::exists(root / "user_file"));
	}
};

TESTER_COMMON_MAIN("/src/common/artifacts/tests/");
