// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <artifacts/artifacts.hpp>
#include <artifacts/typed_data.hpp>
#include <filesystem/file.hpp>

#include <cassert>
#include <fstream>
#include <span>
#include <string_view>

constexpr int VALUE = 42;

struct SimpleStruct {
	float     x;
	long long z;
	bool      operator==(const SimpleStruct& other) const noexcept = default;
};

int main() {
	fs::File fs_root_file      = base::valueOrPanic(fs::FileManager::createRandomTempDirectory());
	std::filesystem::path root = fs_root_file.getFilePath().getPath();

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
		assert(artifacts::getData<decltype(VALUE)>(blob0).value() == VALUE);

		// Save struct
		auto blob1 = collection.blobArtifactAtOrNew(b1);
		artifacts::setData(blob1, simple_struct);

		// Create a file artifact. Its file is written through the artifact, which makes the
		// write atomic and records the file as the cache's.
		auto                       file0   = base::valueOrPanic(collection.fileArtifactAtOrNew(f0));
		constexpr std::string_view CONTENT = "Hello!\n";
		base::valueOrPanic(file0.write(std::as_bytes(std::span(CONTENT))), "writing f0");

		auto sub_collection = base::valueOrPanic(collection.subCollectionAtOrNew(s0));
		auto sub_blob0      = sub_collection->blobArtifactAtOrNew(b0);
		artifacts::setData(sub_blob0, VALUE + 1);

		// Flush the collection before removing the object to save the blobs.
		collection.flush();
	}
	{
		// Restore a collection
		artifacts::ArtifactCollection collection(root);

		assert(
			artifacts::getData<decltype(VALUE)>(collection.blobArtifactAtMaybe(b0).value()).value()
		    == VALUE
		);

		assert(
			artifacts::getData<SimpleStruct>(collection.blobArtifactAtMaybe(b1).value()).value()
		    == simple_struct
		);

		auto          file0 = collection.fileArtifactAtMaybe(f0).value();
		std::ifstream file(file0.path.getPath());
		std::string   data;
		file >> data;
		file.close();
		assert(data == "Hello!");

		auto sub = collection.subCollectionAtMaybe(s0).value();
		assert(
			artifacts::getData<decltype(VALUE)>(sub->blobArtifactAtMaybe(b0).value()).value()
		    == VALUE + 1
		);
	}

	return 0;
}
