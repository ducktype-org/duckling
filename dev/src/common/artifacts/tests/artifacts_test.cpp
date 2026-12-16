// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/types/expected_utils.hpp>

#include <artifacts/artifacts.hpp>
#include <artifacts/build_id.hpp>
#include <artifacts/module_flags/module_flags.hpp>
#include <artifacts/typed_data.hpp>
#include <tester/tester.hpp>

#include <array>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

constexpr int VALUE = 42;

class ArtifactsTester: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS ArtifactsTester

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(simpleTest);
		TESTER_ADD_TEST(buildIdMismatchRemovesOnlyOwnedArtifacts);
		TESTER_ADD_TEST(missingBuildIdRemovesOwnedArtifacts);
		TESTER_ADD_TEST(foreignFolderIsLeftAlone);
		TESTER_ADD_TEST(corruptedArtcIsDiscarded);
		TESTER_ADD_TEST(oversizedSizeFieldIsRejected);
		TESTER_ADD_TEST(leftoverTempFilesAreNotAdopted);
		TESTER_ADD_TEST(unflushedArtifactsAreRemoved);
		TESTER_ADD_TEST(truncatedListLineIsIgnored);
		TESTER_ADD_TEST(artcWithoutOwnedListIsNotLoaded);
		TESTER_ADD_TEST(absoluteOutputNameIsNotOwned);
		TESTER_ADD_TEST(dotEntryIsIgnored);
		TESTER_ADD_TEST(normalizedNamesAreOwned);
		TESTER_ADD_TEST(artifactOutsideTheCacheIsNotOwned);
		TESTER_ADD_TEST(entriesThroughSymlinksAreSkipped);
		TESTER_ADD_TEST(relativeRootWorks);
		TESTER_ADD_TEST(unusedFileArtifactsAreRemoved);
		TESTER_ADD_TEST(lookedUpArtifactsAreKept);
		TESTER_ADD_TEST(newArtifactIsOnlyAPath);
		TESTER_ADD_TEST(reuseOfRemovedFileIsAMiss);
		TESTER_ADD_TEST(removeCacheRemovesOnlyOwned);
		TESTER_ADD_TEST(removeCacheRemovesLeftoverTempFiles);
		TESTER_ADD_TEST(removeCacheWithoutCache);
		TESTER_ADD_TEST(removeCacheIsDescribed);
		TESTER_ADD_TEST(removeCacheThatCannotFinish);
		TESTER_ADD_TEST(deleteFileArtifactThatCannotBeRemoved);
		TESTER_ADD_TEST(flushIntoRemovedFolderIsReported);
		TESTER_ADD_TEST(staleTempFilesAreRemoved);
		TESTER_ADD_TEST(listEntriesOutsideTheCacheAreIgnored);
		TESTER_ADD_TEST(damagedBlobReadsAsEmpty);
		TESTER_ADD_TEST(toolWritesThroughBeginWrite);
		TESTER_ADD_TEST(upToDateListIsNotRewritten);
		TESTER_ADD_TEST(entryOfAnotherKindIsLeftAlone);
		TESTER_ADD_TEST(entriesAreRecordedWhenMade);
		TESTER_ADD_TEST(entriesThroughSymlinksCannotBeMade);
	}

private:
	struct SimpleStruct {
		float     x;
		long long z;
		bool      operator==(const SimpleStruct& other) const noexcept = default;
	};

	void simpleTest() {
		fs::File fs_root_path = base::valueOrPanic(fs::FileManager::createRandomTempDirectory());
		std::filesystem::path root = fs_root_path.getFilePath().getPath();

		const auto b0 = base::StrID("b0");
		const auto b1 = base::StrID("b1");
		const auto f0 = base::StrID("f0");
		const auto s0 = base::StrID("s0");

		SimpleStruct simple_struct{ .x = 10.5, .z = 50 };
		{
			// Create a collection
			artifacts::ArtifactCollection collection(root);

			// Create a simple blob artifact
			auto blob0 = collection.blobArtifactAtOrNew(b0);
			artifacts::setData<decltype(VALUE)>(blob0, VALUE);
			ASSERT_TRUE(artifacts::getData<decltype(VALUE)>(blob0).value() == VALUE);

			// Save struct
			auto blob1 = collection.blobArtifactAtOrNew(b1);
			artifacts::setData(blob1, simple_struct);

			// Create a file artifact
			auto file0 = base::valueOrPanic(collection.fileArtifactAtOrNew(f0));
			writeArtifact(file0, "Hello!\n");

			auto sub_collection = base::valueOrPanic(collection.subCollectionAtOrNew(s0));
			auto sub_blob0      = sub_collection->blobArtifactAtOrNew(b0);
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

			auto          file0 = collection.fileArtifactAtMaybe(f0).value();
			std::ifstream file(file0.path.getPath());
			std::string   data;
			file >> data;
			file.close();
			ASSERT_TRUE(data == "Hello!");

			auto sub = collection.subCollectionAtMaybe(s0).value();
			ASSERT_TRUE(
				artifacts::getData<decltype(VALUE)>(sub->blobArtifactAtMaybe(b0).value()).value()
			    == VALUE + 1
			);
		}
	}

	void damagedBlobReadsAsEmpty() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();

		artifacts::ArtifactCollection collection(root);

		// A blob holding a real SimpleStruct still reads back.
		const SimpleStruct simple_struct{ .x = 10.5, .z = 50 };
		auto               good = collection.blobArtifactAtOrNew(base::StrID("good"));
		artifacts::setData(good, simple_struct);
		ASSERT_TRUE(artifacts::getData<SimpleStruct>(good).value() == simple_struct);

		// The same bytes, cut in half.
		const auto        view = good.getDataView();
		std::vector<byte> truncated(view.getBegin(), view.getBegin() + (view.size() / 2));
		auto              cut = collection.blobArtifactAtOrNew(base::StrID("cut"));
		cut.setData(truncated.data(), truncated.size());
		ASSERT_TRUE(artifacts::getData<SimpleStruct>(cut).empty());

		// A blob far too small to be a SimpleStruct at all.
		const std::array<byte, 2> stub{ byte{ 0xAB }, byte{ 0xCD } };
		auto                      tiny = collection.blobArtifactAtOrNew(base::StrID("tiny"));
		tiny.setData(stub.data(), stub.size());
		ASSERT_TRUE(artifacts::getData<SimpleStruct>(tiny).empty());
	}

	static void writeFile(const std::filesystem::path& path, std::string_view content) {
		std::ofstream out(path, std::ios::binary);
		out << content;
	}

	// Writes a file artifact the way the compiler does.
	static void writeArtifact(
		const std::expected<artifacts::FileArtifact, std::string>& artifact, std::string_view content
	) {
		writeArtifact(base::valueOrPanic(artifact, "making an artifact"), content);
	}

	static void writeArtifact(const artifacts::FileArtifact& artifact, std::string_view content) {
		base::valueOrPanic(artifact.write(std::as_bytes(std::span(content))), "writing an artifact");
	}

	static std::string readFile(const std::filesystem::path& path) {
		std::ifstream     in(path, std::ios::binary);
		std::stringstream ss;
		ss << in.rdbuf();
		return ss.str();
	}

	static std::filesystem::path artcOf(const std::filesystem::path& dir) {
		return dir / (dir.filename().string() + ".artc");
	}

	static bool hasCurrentBuildId(const std::filesystem::path& root) {
		return readFile(root / artifacts::ArtifactCollection::BUILD_ID_FILE)
		    == std::string(artifacts::BUILD_ID);
	}

	/**
	 * Builds and flushes a cache with one of each kind of artifact: blob `b0`, file `f0`, and
	 * sub-collection `s0` holding blob `b0` and file `f1`.
	 */
	static void buildCache(const std::filesystem::path& root) {
		artifacts::ArtifactCollection collection(root);
		auto                          blob = collection.blobArtifactAtOrNew(base::StrID("b0"));
		artifacts::setData(blob, VALUE);
		writeArtifact(collection.fileArtifactAtOrNew(base::StrID("f0")), "f0");
		auto sub      = base::valueOrPanic(collection.subCollectionAtOrNew(base::StrID("s0")));
		auto sub_blob = sub->blobArtifactAtOrNew(base::StrID("b0"));
		artifacts::setData(sub_blob, VALUE + 1);
		writeArtifact(sub->fileArtifactAtOrNew(base::StrID("f1")), "f1");
		collection.flush();
	}

	// Puts files the cache does not own next to the ones it does, at both levels.
	static void addUserFiles(const std::filesystem::path& root) {
		writeFile(root / "user_file", "keep me");
		std::filesystem::create_directory(root / "user_dir");
		writeFile(root / "user_dir" / "inside", "keep me");
		writeFile(root / "s0" / "user_file", "keep me");
	}

	void assertUserFilesKept(const std::filesystem::path& root) {
		ASSERT_TRUE(readFile(root / "user_file") == "keep me");
		ASSERT_TRUE(readFile(root / "user_dir" / "inside") == "keep me");
		ASSERT_TRUE(readFile(root / "s0" / "user_file") == "keep me");
	}

	void assertOwnedArtifactsRemoved(
		const std::filesystem::path& root, artifacts::ArtifactCollection& collection
	) {
		ASSERT_TRUE(!std::filesystem::exists(root / "f0"));
		ASSERT_TRUE(!std::filesystem::exists(root / "s0" / "f1"));
		ASSERT_TRUE(!std::filesystem::exists(artcOf(root / "s0")));
		ASSERT_TRUE(collection.blobArtifactAtMaybe(base::StrID("b0")).empty());
		ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("f0")).empty());
		ASSERT_TRUE(collection.subCollectionAtMaybe(base::StrID("s0")).empty());
	}

	void buildIdMismatchRemovesOnlyOwnedArtifacts() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		addUserFiles(root);
		writeFile(
			root / artifacts::ArtifactCollection::BUILD_ID_FILE,
			"stale-build-id-that-cannot-match-a-real-sha256"
		);

		{
			artifacts::ArtifactCollection collection(root);
			assertOwnedArtifactsRemoved(root, collection);
			assertUserFilesKept(root);
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("user_file")).empty());
			collection.flush();
		}
		ASSERT_TRUE(hasCurrentBuildId(root));
		// The build id is the cache's own bookkeeping, not an artifact.
		ASSERT_TRUE(
			readFile(root / artifacts::ArtifactCollection::OWNED_LIST_FILE).find(".build_id")
		    == std::string::npos
		);
	}

	void missingBuildIdRemovesOwnedArtifacts() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		addUserFiles(root);
		std::filesystem::remove(root / artifacts::ArtifactCollection::BUILD_ID_FILE);

		artifacts::ArtifactCollection collection(root);
		assertOwnedArtifactsRemoved(root, collection);
		assertUserFilesKept(root);
	}

	// The `-a .` case: the artifacts folder is a folder of the user's own files.
	void foreignFolderIsLeftAlone() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		writeFile(root / "main.dk", "source");
		std::filesystem::create_directory(root / "src");
		writeFile(root / "src" / "lib.dk", "source");

		for (int build = 0; build < 3; build++) {
			artifacts::ArtifactCollection collection(root);
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("main.dk")).empty());
			ASSERT_TRUE(collection.subCollectionAtMaybe(base::StrID("src")).empty());
			collection.flush();
		}
		ASSERT_TRUE(readFile(root / "main.dk") == "source");
		ASSERT_TRUE(readFile(root / "src" / "lib.dk") == "source");
		// The user's folders are never taken for sub-collections, so nothing is written there.
		ASSERT_TRUE(!std::filesystem::exists(artcOf(root / "src")));
	}

	void corruptedArtcIsDiscarded() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		addUserFiles(root);
		writeFile(artcOf(root), "5;");

		{
			artifacts::ArtifactCollection collection(root);
			assertOwnedArtifactsRemoved(root, collection);
			assertUserFilesKept(root);
			auto blob = collection.blobArtifactAtOrNew(base::StrID("b0"));
			artifacts::setData(blob, VALUE);
			collection.flush();
		}
		// The build id went with the corrupted cache and has to be written back; otherwise the
		// next build would discard the fresh cache again.
		ASSERT_TRUE(hasCurrentBuildId(root));
		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(
			artifacts::getData<decltype(VALUE)>(
				collection.blobArtifactAtMaybe(base::StrID("b0")).value()
			)
				.value()
		    == VALUE
		);
	}

	// A size field that claims more bytes than the file has must be rejected before anything
	// that size is allocated.
	void oversizedSizeFieldIsRejected() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		writeFile(artcOf(root), "1;4000000000;");

		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(collection.blobArtifactAtMaybe(base::StrID("b0")).empty());
	}

	void leftoverTempFilesAreNotAdopted() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		const auto temp_name = artcOf(root).filename().string() + ".Leftover12345678.tmp";
		writeFile(root / temp_name, "half a cache");
		const auto build_id_temp_name
		    = std::string(artifacts::ArtifactCollection::BUILD_ID_FILE) + ".Leftover12345678.tmp";
		writeFile(root / build_id_temp_name, "half a build id");

		{
			artifacts::ArtifactCollection collection(root);
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID(temp_name)).empty());
		}
		// Clearing the cache also takes the leftover with it.
		std::filesystem::remove(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(!std::filesystem::exists(root / temp_name));
		ASSERT_TRUE(!std::filesystem::exists(root / build_id_temp_name));
	}

	// Entries are recorded when they are created, so a build that dies before flushing still
	// leaves nothing the next cleanup does not know about.
	void unflushedArtifactsAreRemoved() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		{
			artifacts::ArtifactCollection collection(root);
			writeArtifact(collection.fileArtifactAtOrNew(base::StrID("f0")), "f0");
			writeArtifact(
				base::valueOrPanic(collection.subCollectionAtOrNew(base::StrID("s0")))
					->fileArtifactAtOrNew(base::StrID("f1")),
				"f1"
			);
		}
		ASSERT_TRUE(std::filesystem::exists(root / "f0"));

		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(!std::filesystem::exists(root / "f0"));
		ASSERT_TRUE(!std::filesystem::exists(root / "s0"));
	}

	// A list cut short mid-line by a killed build must not have its last, cut name trusted:
	// `main.o` cut to `main` would point at a file that is not ours.
	void truncatedListLineIsIgnored() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		writeFile(
			root / artifacts::ArtifactCollection::OWNED_LIST_FILE, "duckling-artifacts 1\nf main"
		);
		writeFile(root / "main", "user binary");

		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(readFile(root / "main") == "user binary");
	}

	// Without its owned list, a folder is not a collection of ours - not even with an `.artc` in
	// it. Here the lists are lost; the sub-collection folder is left alone by the cleanup, and
	// its `.artc` must not be loaded into a new collection of that name.
	void artcWithoutOwnedListIsNotLoaded() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		std::filesystem::remove(root / artifacts::ArtifactCollection::OWNED_LIST_FILE);
		std::filesystem::remove(root / "s0" / artifacts::ArtifactCollection::OWNED_LIST_FILE);
		writeFile(
			root / artifacts::ArtifactCollection::BUILD_ID_FILE,
			"stale-build-id-that-cannot-match-a-real-sha256"
		);

		artifacts::ArtifactCollection collection(root);
		auto sub = base::valueOrPanic(collection.subCollectionAtOrNew(base::StrID("s0")));
		ASSERT_TRUE(sub->blobArtifactAtMaybe(base::StrID("b0")).empty());
	}

	// `duck` asks for outputs by absolute path. Such an artifact is written there, but never
	// owned: flushing, the temporary-file cleanup and clearing the cache leave it alone.
	void absoluteOutputNameIsNotOwned() {
		std::filesystem::path outer
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto root = outer / "cache";
		std::filesystem::create_directory(root);
		const auto app = outer / "elsewhere_app";
		{
			artifacts::ArtifactCollection collection(root);
			const auto                    artifact
			    = base::valueOrPanic(collection.fileArtifactAtOrNew(base::StrID(app.string())));
			ASSERT_TRUE(artifact.path.getPath() == app);
			writeArtifact(artifact, "user binary");
			ASSERT_TRUE(collection.removeTemporaryFilesOlderThan(timer::Duration::fromDays(1)) == 0);
			collection.flush();
		}
		ASSERT_TRUE(
			readFile(root / artifacts::ArtifactCollection::OWNED_LIST_FILE).find("elsewhere_app")
		    == std::string::npos
		);
		std::filesystem::remove(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(readFile(app) == "user binary");
	}

	// `.` names the collection's own folder: taken for a sub-collection, it would recurse into
	// itself until the path got too long, and the build would crash on every run.
	void dotEntryIsIgnored() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		for (const auto* name: { ".", "./", "s0/..", "./." }) {
			writeFile(
				root / artifacts::ArtifactCollection::OWNED_LIST_FILE,
				std::string("duckling-artifacts 1\nc s0\nc ") + name + "\n"
			);
			{
				artifacts::ArtifactCollection collection(root);
				collection.flush();
			}
			// The discard path walks the list too.
			std::filesystem::remove(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
			artifacts::ArtifactCollection collection(root);
			collection.flush();
		}
	}

	// A name that only looks different (`./f0`) is still ours.
	void normalizedNamesAreOwned() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		{
			artifacts::ArtifactCollection collection(root);
			std::ignore = base::valueOrPanic(collection.fileArtifactAtOrNew(base::StrID("./f0")));
			collection.flush();
		}
		std::filesystem::remove(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(!std::filesystem::exists(root / "f0"));
	}

	// An output asked for outside the artifacts folder (`--output-file-name ../app`) is written
	// there, but clearing the cache must not remove it.
	void artifactOutsideTheCacheIsNotOwned() {
		std::filesystem::path outer
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto root = outer / "cache";
		std::filesystem::create_directory(root);
		{
			artifacts::ArtifactCollection collection(root);
			writeArtifact(collection.fileArtifactAtOrNew(base::StrID("../app")), "user binary");
			collection.flush();
		}
		ASSERT_TRUE(
			readFile(root / artifacts::ArtifactCollection::OWNED_LIST_FILE).find("app")
		    == std::string::npos
		);
		std::filesystem::remove(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(readFile(outer / "app") == "user binary");
	}

	// The system follows a symlink in the middle of a path silently, so `link/victim` with `link`
	// pointing out of the cache names a file outside it. Entries reached through a symlink are
	// not ours, wherever the symlink sits in the path.
	void entriesThroughSymlinksAreSkipped() {
		std::filesystem::path outer
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto root = outer / "cache";
		std::filesystem::create_directory(root);
		std::filesystem::create_directory(outer / "elsewhere");
		writeFile(outer / "elsewhere" / "victim", "keep me");
		writeFile(outer / "target", "keep me");
		std::filesystem::create_directory_symlink(outer / "elsewhere", root / "link");
		std::filesystem::create_symlink(outer / "target", root / "file_link");
		std::filesystem::create_directory_symlink(outer / "elsewhere", root / "dir_link");
		// A matching build id, so that the first block really goes through `loadData`; without
		// one, the cleanup would remove the list before `loadData` ever saw it.
		buildCache(root);
		writeFile(
			root / artifacts::ArtifactCollection::OWNED_LIST_FILE,
			"duckling-artifacts 1\nf link/victim\nf file_link\nc dir_link\n"
		);

		{
			artifacts::ArtifactCollection collection(root);
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("link/victim")).empty());
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("file_link")).empty());
			ASSERT_TRUE(collection.subCollectionAtMaybe(base::StrID("dir_link")).empty());
		}
		// No build id: the cleanup runs over the list, and must leave all of it alone.
		std::filesystem::remove(root / artifacts::ArtifactCollection::BUILD_ID_FILE);
		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(readFile(outer / "elsewhere" / "victim") == "keep me");
		ASSERT_TRUE(readFile(outer / "target") == "keep me");
		ASSERT_TRUE(std::filesystem::is_symlink(root / "file_link"));
		ASSERT_TRUE(std::filesystem::is_symlink(root / "dir_link"));
	}

	// The default artifacts folder is relative (`./duck_build/`), so every path the cache builds
	// is relative too.
	void relativeRootWorks() {
		std::filesystem::path outer
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto old_cwd = std::filesystem::current_path();
		std::filesystem::current_path(outer);
		std::filesystem::create_directory("cache");
		const std::filesystem::path root("./cache/");
		buildCache(root);
		writeFile(artcOf(root), "5;");
		{
			artifacts::ArtifactCollection collection(root);
			collection.flush();
		}
		const bool has_build_id = hasCurrentBuildId(root);
		std::filesystem::current_path(old_cwd);
		ASSERT_TRUE(has_build_id);
		ASSERT_TRUE(!std::filesystem::exists(outer / "cache" / "f0"));
	}

	static void makeUnusedFor(const std::filesystem::path& path, std::chrono::days days) {
		std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now() - days);
	}

	// Artifacts nobody has written or reused for the given time are removed, in sub-collections
	// too; recently used ones, and files that are not ours, stay.
	void unusedFileArtifactsAreRemoved() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		addUserFiles(root);
		makeUnusedFor(root / "f0", std::chrono::days(8));
		makeUnusedFor(root / "s0" / "f1", std::chrono::days(8));
		makeUnusedFor(root / "user_file", std::chrono::days(8));
		{
			artifacts::ArtifactCollection collection(root);
			writeArtifact(collection.fileArtifactAtOrNew(base::StrID("fresh")), "x");
			ASSERT_TRUE(collection.removeFileArtifactsUnusedFor(timer::Duration::fromDays(7)) == 2);
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("f0")).empty());
			collection.flush();
		}
		ASSERT_TRUE(!std::filesystem::exists(root / "f0"));
		ASSERT_TRUE(!std::filesystem::exists(root / "s0" / "f1"));
		ASSERT_TRUE(std::filesystem::exists(root / "fresh"));
		assertUserFilesKept(root);
		// The removed artifacts are dropped from the list on flush.
		ASSERT_TRUE(
			readFile(root / artifacts::ArtifactCollection::OWNED_LIST_FILE).find("f0")
		    == std::string::npos
		);
	}

	// Every way of getting hold of an existing artifact marks it as used, so none of them can
	// leave an artifact in use looking unused to the cleanup.
	void lookedUpArtifactsAreKept() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		writeFile(root / "s0" / "f2", "f2");
		{
			artifacts::ArtifactCollection collection(root);
			std::ignore = base::valueOrPanic(collection.subCollectionAtMaybe(base::StrID("s0"))
			                                     .value()
			                                     ->fileArtifactAtOrNew(base::StrID("f2")));
			collection.flush();
		}
		for (const auto& file: { root / "f0", root / "s0" / "f1", root / "s0" / "f2" })
			makeUnusedFor(file, std::chrono::days(8));

		artifacts::ArtifactCollection collection(root);
		auto sub = collection.subCollectionAtMaybe(base::StrID("s0")).value();
		ASSERT_HAS_VALUE(collection.fileArtifactAtMaybe(base::StrID("f0")));
		std::ignore = sub->fileArtifactAtMaybe(base::StrID("f1")).value();
		std::ignore = base::valueOrPanic(sub->fileArtifactAtOrNew(base::StrID("f2")));
		ASSERT_TRUE(collection.removeFileArtifactsUnusedFor(timer::Duration::fromDays(7)) == 0);
		ASSERT_TRUE(readFile(root / "f0") == "f0");
		ASSERT_TRUE(readFile(root / "s0" / "f1") == "f1");
		ASSERT_TRUE(readFile(root / "s0" / "f2") == "f2");
		ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("missing")).empty());
	}

	// A new file artifact is only a place in the cache: nothing is on disk until it is written.
	// `fileArtifactAtOrNew` on one whose file another build removed hands it out for writing,
	// while `fileArtifactAtMaybe` treats it as a cache miss.
	void newArtifactIsOnlyAPath() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);

		artifacts::ArtifactCollection collection(root);
		const auto fresh = base::valueOrPanic(collection.fileArtifactAtOrNew(base::StrID("fresh")));
		ASSERT_TRUE(fresh.path.targetKind() == fs::EntryKind::Missing);
		ASSERT_TRUE(fresh.path.isAbsolute());

		std::filesystem::remove(root / "f0");
		const auto removed = base::valueOrPanic(collection.fileArtifactAtOrNew(base::StrID("f0")));
		ASSERT_TRUE(removed.path.getPath().filename() == "f0");
		ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("fresh")).empty());
	}

	// A file another build removed after this one loaded the collection is a cache miss, not a
	// file artifact pointing at nothing.
	void reuseOfRemovedFileIsAMiss() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);

		artifacts::ArtifactCollection collection(root);
		std::filesystem::remove(root / "f0");
		ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("f0")).empty());
		ASSERT_TRUE(!std::filesystem::exists(root / "f0"));
		ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("f0")).empty());
	}

	// `duckc clean`: everything the cache owns goes, nothing else does.
	void removeCacheRemovesOnlyOwned() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		addUserFiles(root);

		ASSERT_TRUE(
			artifacts::removeCache(root).outcome == artifacts::CacheRemoval::Outcome::Removed
		);
		ASSERT_TRUE(!std::filesystem::exists(root / "f0"));
		ASSERT_TRUE(!std::filesystem::exists(root / "s0" / "f1"));
		ASSERT_TRUE(!std::filesystem::exists(artcOf(root)));
		ASSERT_TRUE(!std::filesystem::exists(root / artifacts::ArtifactCollection::BUILD_ID_FILE));
		ASSERT_TRUE(!std::filesystem::exists(root / artifacts::ArtifactCollection::OWNED_LIST_FILE));
		assertUserFilesKept(root);
	}

	// `duckc clean` on a folder that holds nothing of the cache's - missing, empty, or the user's
	// own files (`-a .`) - removes nothing; a file is reported as not a folder.
	void removeCacheWithoutCache() {
		using Result = artifacts::CacheRemoval::Outcome;
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();

		ASSERT_TRUE(artifacts::removeCache(root / "missing").outcome == Result::NothingToRemove);
		ASSERT_TRUE(artifacts::removeCache(root).outcome == Result::NothingToRemove);

		writeFile(root / "main.dk", "source");
		writeFile(root / artifacts::ArtifactCollection::BUILD_ID_FILE, "not ours without a list");
		ASSERT_TRUE(artifacts::removeCache(root).outcome == Result::NothingToRemove);
		ASSERT_TRUE(readFile(root / "main.dk") == "source");
		ASSERT_TRUE(std::filesystem::exists(root / artifacts::ArtifactCollection::BUILD_ID_FILE));

		ASSERT_TRUE(artifacts::removeCache(root / "main.dk").outcome == Result::NotAFolder);
	}

	// What `duckc clean` prints, and whether it exits with an error.
	void removeCacheIsDescribed() {
		const std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto quoted
		    = [](const std::filesystem::path& path) { return "\"" + path.string() + "\""; };

		auto removal = artifacts::removeCache(root);
		ASSERT_TRUE(removal.message == "Nothing to clean in " + quoted(root) + ".");
		ASSERT_TRUE(!removal.failed());

		buildCache(root);
		removal = artifacts::removeCache(root);
		ASSERT_TRUE(removal.message == "Removed the build artifacts in " + quoted(root) + ".");
		ASSERT_TRUE(!removal.failed());

		writeFile(root / "x.dk", "source");
		removal = artifacts::removeCache(root / "x.dk");
		ASSERT_TRUE(removal.message == "Error: " + quoted(root / "x.dk") + " is not a folder.");
		ASSERT_TRUE(removal.failed());

		buildCache(root);
		std::filesystem::remove(artcOf(root));
		std::filesystem::create_directory(artcOf(root));
		writeFile(artcOf(root) / "inside", "x");
		removal = artifacts::removeCache(root);
		ASSERT_TRUE(removal.message.starts_with(
			"Error: some artifacts in " + quoted(root) + " could not be removed"
		));
		ASSERT_TRUE(removal.failed());
	}

	// Something owned that cannot be removed is reported and skipped; the rest still goes, and
	// the list stays so that a later cleanup still knows about what is left.
	void removeCacheThatCannotFinish() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		// The `.artc` turned into a folder with something in it: removing it fails.
		std::filesystem::remove(artcOf(root));
		std::filesystem::create_directory(artcOf(root));
		writeFile(artcOf(root) / "inside", "x");

		ASSERT_TRUE(
			artifacts::removeCache(root).outcome == artifacts::CacheRemoval::Outcome::Incomplete
		);
		ASSERT_TRUE(!std::filesystem::exists(root / "f0"));
		ASSERT_TRUE(std::filesystem::exists(root / artifacts::ArtifactCollection::OWNED_LIST_FILE));
	}

	// A file artifact that cannot be removed is reported, and stays an artifact.
	void deleteFileArtifactThatCannotBeRemoved() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);

		artifacts::ArtifactCollection collection(root);
		std::filesystem::remove(root / "f0");
		std::filesystem::create_directory(root / "f0");
		writeFile(root / "f0" / "inside", "x");
		ASSERT_TRUE(!collection.deleteFileArtifact(base::StrID("f0")));
		ASSERT_TRUE(std::filesystem::exists(root / "f0" / "inside"));
		ASSERT_TRUE(!collection.deleteFileArtifact(base::StrID("never_created")));
	}

	// A cache that cannot be saved costs the next build its speed-up, not this build: the
	// failure is reported and the flush carries on.
	void flushIntoRemovedFolderIsReported() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		artifacts::ArtifactCollection collection(root);
		auto                          blob = collection.blobArtifactAtOrNew(base::StrID("b0"));
		artifacts::setData(blob, VALUE);
		std::filesystem::remove_all(root);

		collection.flush();
		ASSERT_TRUE(!std::filesystem::exists(root));
	}

	// A killed write leaves `<name>.<random>.tmp` next to an artifact; it belongs to the artifact.
	// Files that only look similar, or sit next to the user's files, are not ours.
	void removeCacheRemovesLeftoverTempFiles() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		addUserFiles(root);
		writeFile(root / "f0.Killed1234567890.tmp", "half");
		writeFile(root / "s0" / "f1.Killed4567890123.tmp", "half");
		writeFile(root / "user_file.Killed7890123456.tmp", "keep me");
		writeFile(root / "f0.backup.copy.tmp", "keep me");
		// The user's backup of our artifact: the part between the dots is not our random part.
		writeFile(root / "f0.backup.tmp", "keep me");

		ASSERT_TRUE(
			artifacts::removeCache(root).outcome == artifacts::CacheRemoval::Outcome::Removed
		);
		ASSERT_TRUE(!std::filesystem::exists(root / "f0.Killed1234567890.tmp"));
		ASSERT_TRUE(!std::filesystem::exists(root / "s0" / "f1.Killed4567890123.tmp"));
		ASSERT_TRUE(readFile(root / "user_file.Killed7890123456.tmp") == "keep me");
		ASSERT_TRUE(readFile(root / "f0.backup.copy.tmp") == "keep me");
		ASSERT_TRUE(readFile(root / "f0.backup.tmp") == "keep me");
	}

	// In a normal build, only leftovers too old to belong to a write still in progress go.
	void staleTempFilesAreRemoved() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		addUserFiles(root);
		writeFile(root / "f0.OldWrite00000001.tmp", "half");
		writeFile(root / "s0" / "f1.OldWrite00000002.tmp", "half");
		writeFile(root / "f0.FreshWrite000001.tmp", "in progress");
		writeFile(root / "user_file.OldWrite00000003.tmp", "keep me");
		writeFile(root / "f0.backup.tmp", "keep me");
		makeUnusedFor(root / "f0.backup.tmp", std::chrono::days(2));
		for (const auto& old: { root / "f0.OldWrite00000001.tmp",
		                        root / "s0" / "f1.OldWrite00000002.tmp",
		                        root / "user_file.OldWrite00000003.tmp" })
			makeUnusedFor(old, std::chrono::days(2));

		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(collection.removeTemporaryFilesOlderThan(timer::Duration::fromDays(1)) == 2);
		ASSERT_TRUE(!std::filesystem::exists(root / "f0.OldWrite00000001.tmp"));
		ASSERT_TRUE(!std::filesystem::exists(root / "s0" / "f1.OldWrite00000002.tmp"));
		ASSERT_TRUE(readFile(root / "f0.FreshWrite000001.tmp") == "in progress");
		ASSERT_TRUE(readFile(root / "user_file.OldWrite00000003.tmp") == "keep me");
		ASSERT_TRUE(readFile(root / "f0.backup.tmp") == "keep me");
	}

	// Names are read back from disk, so the cleanup must not follow one out of the cache.
	void listEntriesOutsideTheCacheAreIgnored() {
		std::filesystem::path outer
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto root = outer / "cache";
		std::filesystem::create_directory(root);
		writeFile(outer / "outside", "keep me");
		writeFile(
			root / artifacts::ArtifactCollection::OWNED_LIST_FILE,
			"duckling-artifacts 1\nf ../outside\nf " + (outer / "outside").string() + "\n"
		);

		artifacts::ArtifactCollection collection(root);
		ASSERT_TRUE(readFile(outer / "outside") == "keep me");
	}

	// A tool (a linker, an archiver) writes the temporary file it is given; only a committed file
	// replaces the previous one, and the temporary file is named so that the cleanup finds it.
	void toolWritesThroughBeginWrite() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		artifacts::ArtifactCollection collection(root);
		const auto app = base::valueOrPanic(collection.fileArtifactAtOrNew(base::StrID("app")));
		writeArtifact(app, "previous");

		{
			auto       output    = app.beginWrite();
			const auto temp_name = output.tempPath().fileName();
			ASSERT_TRUE(temp_name.starts_with("app.") && temp_name.ends_with(".tmp"));
			const auto random = std::string_view(temp_name).substr(4, temp_name.size() - 8);
			ASSERT_TRUE(random.size() == artifacts::TEMP_FILE_RANDOM_LENGTH);
			ASSERT_TRUE(std::ranges::all_of(random, [](char c) {
				return std::isalnum(static_cast<unsigned char>(c)) != 0;
			}));
			writeFile(output.tempPath().getPath(), "half");
			// The tool failed.
			base::valueOrPanic(std::move(output).discard(), "discarding the output");
		}
		ASSERT_TRUE(readFile(root / "app") == "previous");

		{
			auto output = app.beginWrite();
			writeFile(output.tempPath().getPath(), "linked");
			base::valueOrPanic(std::move(output).commit(), "committing the output");
		}
		ASSERT_TRUE(readFile(root / "app") == "linked");
		// Only app and the list are there - no temporary file.
		ASSERT_TRUE(std::distance(std::filesystem::directory_iterator(root), {}) == 2);
	}

	// Entries are appended as they are written, so a flush that has nothing to drop leaves the
	// list as it is: no rewrite, and so no chance of losing an entry another build appends.
	void upToDateListIsNotRewritten() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		const auto list   = root / artifacts::ArtifactCollection::OWNED_LIST_FILE;
		const auto before = readFile(list);
		// A rewrite replaces the file, so a mark only the old file holds shows whether it was.
		std::filesystem::permissions(
			list, std::filesystem::perms::others_exec, std::filesystem::perm_options::add
		);
		{
			artifacts::ArtifactCollection collection(root);
			ASSERT_TRUE(collection.fileArtifactAtMaybe(base::StrID("f0")).has_value());
			collection.flush();
		}
		ASSERT_TRUE(readFile(list) == before);
		// An up-to-date list is not rewritten.
		ASSERT_TRUE(
			(std::filesystem::status(list).permissions() & std::filesystem::perms::others_exec)
		    != std::filesystem::perms::none
		);

		// A list that names a file that is gone is rewritten without it.
		{
			artifacts::ArtifactCollection collection(root);
			std::filesystem::remove(root / "f0");
			collection.flush();
		}
		ASSERT_TRUE(readFile(list).find("f0") == std::string::npos);
	}

	// The cleanup removes only what is what the list says it is: a file recorded as an artifact
	// that is a folder now, or a folder recorded as a sub-collection that is a file now, stays.
	void entryOfAnotherKindIsLeftAlone() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		buildCache(root);
		std::filesystem::remove(root / "f0");
		std::filesystem::create_directory(root / "f0");
		writeFile(root / "f0" / "inside", "keep me");
		std::filesystem::remove_all(root / "s0");
		writeFile(root / "s0", "keep me");

		std::ignore = artifacts::removeCache(root);
		ASSERT_TRUE(readFile(root / "f0" / "inside") == "keep me");
		ASSERT_TRUE(readFile(root / "s0") == "keep me");
	}

	// A collection has its folder, recorded in the parent's list, as soon as it is made; a file
	// artifact is recorded in the list as soon as it is made, before anything is written.
	void entriesAreRecordedWhenMade() {
		std::filesystem::path root
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto list_of = [](const std::filesystem::path& dir) {
			return readFile(dir / artifacts::ArtifactCollection::OWNED_LIST_FILE);
		};
		artifacts::ArtifactCollection collection(root);
		auto outer = base::valueOrPanic(collection.subCollectionAtOrNew(base::StrID("outer")));
		auto inner = base::valueOrPanic(outer->subCollectionAtOrNew(base::StrID("inner")));
		ASSERT_TRUE(std::filesystem::is_directory(root / "outer" / "inner"));
		ASSERT_TRUE(list_of(root).find("c outer\n") != std::string::npos);
		ASSERT_TRUE(list_of(root / "outer").find("c inner\n") != std::string::npos);

		const auto app = base::valueOrPanic(inner->fileArtifactAtOrNew(base::StrID("bin/app")));
		ASSERT_TRUE(std::filesystem::is_directory(root / "outer" / "inner" / "bin"));
		ASSERT_TRUE(!std::filesystem::exists(app.path.getPath()));
		ASSERT_TRUE(list_of(root / "outer" / "inner").find("f bin/app\n") != std::string::npos);
	}

	// Below the artifacts folder the cache never goes through a symbolic link: an entry that
	// would be reached through one cannot be made, so nothing is written where the link points.
	void entriesThroughSymlinksCannotBeMade() {
		std::filesystem::path outer
		    = base::valueOrPanic(fs::FileManager::createRandomTempDirectory())
		          .getFilePath()
		          .getPath();
		const auto root = outer / "cache";
		std::filesystem::create_directories(root);
		std::filesystem::create_directories(outer / "elsewhere");
		std::filesystem::create_directory_symlink(outer / "elsewhere", root / "bin");

		artifacts::ArtifactCollection collection(root);
		auto                          file = collection.fileArtifactAtOrNew(base::StrID("bin/app"));
		ASSERT_NO_VALUE(file);
		ASSERT_TRUE(file.error().find("symbolic link") != std::string::npos);
		auto sub = collection.subCollectionAtOrNew(base::StrID("bin"));
		ASSERT_NO_VALUE(sub);
		ASSERT_TRUE(std::filesystem::is_empty(outer / "elsewhere"));

		// The artifacts folder itself may well be reached through a link: that is the user's.
		std::filesystem::create_directory_symlink(root, outer / "linked_cache");
		artifacts::ArtifactCollection through_link(outer / "linked_cache");
		ASSERT_HAS_VALUE(through_link.fileArtifactAtOrNew(base::StrID("f0")));
	}
};

TESTER_COMMON_MAIN("/src/common/artifacts/tests/");
