// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "artc_format.hpp"
#include "cache_cleanup.hpp"
#include "cache_files.hpp"
#include "owned_list.hpp"
#include "temp_files.hpp"

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/str/str_utils.hpp>

#include <artifacts/artifacts.hpp>
#include <artifacts/build_id.hpp>
#include <artifacts/module_flags/module_flags.hpp>
#include <filesystem/file.hpp>
#include <logger/file_failures.hpp>
#include <logger/logger.hpp>

#include <algorithm>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace artifacts::detail;

void artifacts::BlobArtifact::setData(const byte* ptr, usize n_bytes) {
	parent->setBlobData(*this, ptr, n_bytes);
}

base::RawView artifacts::BlobArtifact::getDataView() const {
	return parent->getBlobDataView(*this);
}

std::expected<void, std::string> artifacts::FileArtifact::write(std::span<const byte> content) const {
	const auto temp = parent->prepareFileWrite(name);
	if (!temp.has_value()) return std::unexpected(temp.error());
	return fs::writeFileAtomically(path, temp.value(), content);
}

std::expected<fs::AtomicFile, std::string> artifacts::FileArtifact::beginWrite() const {
	const auto temp = parent->prepareFileWrite(name);
	if (!temp.has_value()) return std::unexpected(temp.error());
	return fs::AtomicFile::begin(path, temp.value());
}

artifacts::CacheRemoval artifacts::removeCache(const fs::FilePath& root) {
	const auto quoted = base::strConcat("\"", root.string(), "\"");
	using Outcome     = CacheRemoval::Outcome;
	// Without the list nothing in the folder is the cache's, so nothing is touched at all.
	const auto nothing_to_remove = CacheRemoval{
		.outcome = Outcome::NothingToRemove,
		.message = base::strConcat("Nothing to clean in ", quoted, "."),
	};
	switch (root.targetKind()) {
	case fs::EntryKind::Missing:
		return nothing_to_remove;
	case fs::EntryKind::Directory:
		break;
	case fs::EntryKind::Unknown:
		return { .outcome = Outcome::NotAFolder,
		         .message = base::strConcat("Error: ", quoted, " cannot be checked.") };
	case fs::EntryKind::File:
	case fs::EntryKind::Symlink:
	case fs::EntryKind::Other:
		return { .outcome = Outcome::NotAFolder,
		         .message = base::strConcat("Error: ", quoted, " is not a folder.") };
	default:
		CORE_PANIC("Unhandled EntryKind");
	}
	// Without the list nothing in the folder is the cache's, so nothing is touched at all.
	if (cacheFilePath(root, CacheFile::OwnedList).targetKind() != fs::EntryKind::File)
		return nothing_to_remove;
	if (removeOwnedContents(root))
		return { .outcome = Outcome::Removed,
		         .message = base::strConcat("Removed the build artifacts in ", quoted, ".") };
	return {
		.outcome = Outcome::Incomplete,
		.message = base::strConcat(
			"Error: some artifacts in ", quoted, " could not be removed; see the warnings above."
		)
	};
}

//////////// COLLECTION EXTERNALLY VISIBLE METHODS ////////////

artifacts::ArtifactCollection::ArtifactCollection(fs::FilePath root): folder(std::move(root)) {
	CORE_ASSERT(
		folder.targetKind() == fs::EntryKind::Directory,
		"ArtifactCollection path is not an existing directory"
	);
	if constexpr (CHECK_BUILD_ID) validateOrWipeBuildId();
	loadData();
}

void artifacts::ArtifactCollection::flush() {
	WithLock lock(*this);
	this->flushNoLock();
}

usize artifacts::ArtifactCollection::removeFileArtifactsUnusedFor(timer::Duration max_age) {
	WithLock lock(*this);

	std::vector<base::StrID> unused;
	for (const auto& [name, stored]: file_artifacts) {
		const auto age = stored.artifact.path.timeSinceModified();
		if (age.has_value() && age.value() > max_age) unused.push_back(name);
	}

	usize removed = 0;
	for (const auto& name: unused) removed += deleteFileArtifactNoLock(name) ? 1 : 0;
	for (auto&& [_, sub_collection]: sub_collections)
		removed += sub_collection->removeFileArtifactsUnusedFor(max_age);
	return removed;
}

usize artifacts::ArtifactCollection::removeTemporaryFilesOlderThan(timer::Duration max_age) {
	WithLock lock(*this);

	std::vector<std::string> written_names = cacheFileNames(folder);
	for (const auto& [name, _]: file_artifacts) written_names.emplace_back(name.strView());

	usize removed = 0;
	for (const auto& temp_file: findTempFiles(folder, written_names)) {
		const auto age = temp_file.timeSinceModified();
		if (age.has_value() && age.value() > max_age && removeOrWarn(temp_file)) removed++;
	}
	for (auto&& [_, sub_collection]: sub_collections)
		removed += sub_collection->removeTemporaryFilesOlderThan(max_age);
	return removed;
}

Ref<artifacts::ArtifactCollection> artifacts::ArtifactCollection::subCollectionAtOrNew(
	base::StrID collection_name
) {
	WithLock lock(*this);
	if (auto existing = sub_collections.atMaybe(collection_name); existing.has_value())
		return existing.value()->refMut();
	return subCollectionNewNoLock(collection_name, false);
}

base::Optional<Ref<artifacts::ArtifactCollection>> artifacts::ArtifactCollection::subCollectionAtMaybe(
	base::StrID collection_name
) {
	WithLock lock(*this);
	return sub_collections.atMaybe(collection_name).map([](const auto& box) {
		return box->refMut();
	});
}

artifacts::FileArtifact artifacts::ArtifactCollection::fileArtifactAtOrNew(
	base::StrID artifact_name
) {
	WithLock lock(*this);
	// For writing: a file another build removed meanwhile is simply written again.
	if (auto existing = file_artifacts.atMaybe(artifact_name); existing.has_value()) {
		std::ignore = fs::FileManager::touchExistingFile(existing.value()->artifact.path);
		return existing.value()->artifact;
	}
	return fileArtifactNewNoLock(artifact_name, false);
}

base::Optional<artifacts::FileArtifact> artifacts::ArtifactCollection::fileArtifactAtMaybe(
	base::StrID artifact_name
) {
	WithLock lock(*this);
	return findAndMarkUsedNoLock(artifact_name);
}

bool artifacts::ArtifactCollection::deleteFileArtifact(base::StrID artifact_name) {
	WithLock lock(*this);
	return deleteFileArtifactNoLock(artifact_name);
}

artifacts::BlobArtifact artifacts::ArtifactCollection::blobArtifactAtOrNew(
	base::StrID artifact_name
) {
	WithLock lock(*this);
	if (auto existing = blob_artifacts.atMaybe(artifact_name); existing.has_value())
		return *existing.value();
	return blobArtifactNewNoLock(artifact_name);
}

base::Optional<artifacts::BlobArtifact> artifacts::ArtifactCollection::blobArtifactAtMaybe(
	base::StrID artifact_name
) const {
	WithLock lock(*this);
	return blob_artifacts.atMaybe(artifact_name).map([](const auto& blob) { return *blob; });
}

void artifacts::ArtifactCollection::setBlobData(
	const BlobArtifact& blob, const byte* ptr, usize n_bytes
) {
	WithLock lock(*this);
	CORE_ASSERT(blob.parent.get() == this, "Blob does not belong to this collection");
	blob_data[blob.name] = makeBox<Bytes>(ptr, ptr + n_bytes);
}

base::RawView artifacts::ArtifactCollection::getBlobDataView(const BlobArtifact& blob) const {
	WithLock lock(*this);
	CORE_ASSERT(blob.parent.get() == this, "Blob does not belong to this collection");
	const auto& data = blob_data[blob.name];
	return { data->data(), data->size() };
}

/////////////////////// LOADING AND DISCARDING //////////////////////

artifacts::ArtifactCollection::ArtifactCollection(
	fs::FilePath path, Ref<ArtifactCollection> parent_collection, std::string name_in_parent
):
	  folder(std::move(path)),
	  parent(parent_collection),
	  name_in_parent(std::move(name_in_parent)) {
	loadData();
}

void artifacts::ArtifactCollection::validateOrWipeBuildId() {
	const auto  build_id_path = cacheFilePath(folder, CacheFile::BuildId);
	std::string stored_id;
	const bool  has_file = build_id_path.targetKind() != fs::EntryKind::Missing;
	if (has_file) {
		// An unreadable build id is as good as a wrong one: the cache cannot be trusted.
		const auto content = fs::File::open(build_id_path).and_then([](const fs::File& file) {
			return file.getContent();
		});
		if (content.has_value()) stored_id = content->view().stdString();
	}

	if (has_file && stored_id == BUILD_ID) {
		flush_build_id = false;
		return;
	}

	if (has_file) {
		CORE_USER_LOG(
			"The artifacts cache at '",
			folder.string(),
			"' was produced by a different build of the compiler (stored build id: ",
			stored_id.empty() ? std::string("<empty>") : stored_id.substr(0, 12) + "...",
			", current build id: ",
			std::string(BUILD_ID).substr(0, 12),
			"...). Removing the cached artifacts and starting fresh.\n"
		);
	} else if (cacheFilePath(folder, CacheFile::OwnedList).targetKind() != fs::EntryKind::Missing) {
		CORE_USER_LOG(
			"The artifacts cache at '",
			folder.string(),
			"' has no build id. Removing the cached artifacts and starting fresh.\n"
		);
	}

	removeOwnedFilesAndReset();
}

void artifacts::ArtifactCollection::loadData() {
	// Without a list this folder is not a collection of ours, so whatever is in it - an `.artc`
	// included - is not ours to load. Flushing writes this collection's own `.artc` over it.
	const auto owned = readOwnedList(folder);
	if (!owned.has_value()) return;

	const auto artc_path = cacheFilePath(folder, CacheFile::Artc);
	if (artc_path.targetKind() != fs::EntryKind::Missing) {
		const auto content = fs::File::open(artc_path).and_then([](const fs::File& file) {
			return file.getContent();
		});
		if (!content.has_value()) {
			resetUnusableCache("cannot be read");
			return;
		}
		const auto view  = content->view();
		const auto blobs = parseArtc(std::span(view.getBegin(), view.size()));
		if (!blobs.has_value()) {
			resetUnusableCache("is corrupted");
			return;
		}
		for (const auto& stored: blobs.value()) {
			const auto blob      = blobArtifactNewNoLock(base::StrID(stored.name));
			blob_data[blob.name] = makeBox<Bytes>(stored.data);
		}
	}

	// Attach the file artifacts and sub-collections. Only what the list names is ours: anything
	// else in the folder belongs to the user or to another tool.
	for (const auto& entry: owned->entries) {
		if (!isOwnable(folder, entry.name)) continue;
		const auto path = entryPath(entry.name);
		const auto name = base::StrID(entry.name);
		if (entry.kind == OWNED_COLLECTION && path.targetKind() == fs::EntryKind::Directory)
			subCollectionNewNoLock(name, true);
		else if (entry.kind == OWNED_FILE && path.targetKind() == fs::EntryKind::File)
			fileArtifactNewNoLock(name, true);
	}
}

void artifacts::ArtifactCollection::resetUnusableCache(std::string_view what_is_wrong) {
	CORE_USER_LOG(
		"The artifacts cache at '",
		folder.string(),
		"' ",
		what_is_wrong,
		". Removing the cached artifacts and starting fresh.\n"
	);
	removeOwnedFilesAndReset();
}

void artifacts::ArtifactCollection::removeOwnedFilesAndReset() {
	removeOwnedContents(folder);
	// Whatever was loaded so far describes a cache that is now gone, so it must not stay in
	// memory - it would be flushed straight back onto disk at exit.
	blob_artifacts.clear();
	blob_data.clear();
	file_artifacts.clear();
	sub_collections.clear();
	// The build id went with the rest; without this, a build that found a matching one would
	// not write it back, and the next build would discard the fresh cache all over again.
	flush_build_id = true;
}

/////////////////////////////// FLUSHING //////////////////////////////

void artifacts::ArtifactCollection::flushNoLock() {
	if (parent) {
		parent.value()->flush();
	} else {
		flushDown();
		if constexpr (CHECK_BUILD_ID) writeBuildIdFile();
	}
}

void artifacts::ArtifactCollection::flushDown() {
	// A collection nothing was written to has no folder; it gets one only if it holds blobs to
	// keep. A folder that cannot be made shows up as a failure to write the `.artc` below.
	const bool has_blobs = !blob_artifacts.empty();
	if (has_blobs) std::ignore = ensureFolder(false);
	if (has_blobs || folder.targetKind() == fs::EntryKind::Directory) {
		writeArtcFile();
		updateOwnedList();
	}

	// Every sub-collection gets its turn whatever happened above: one directory we cannot write
	// to must not cost the whole tree its cache.
	for (auto&& [_, sub_collection]: sub_collections) sub_collection->flushDown();
}

void artifacts::ArtifactCollection::writeArtcFile() const {
	CORE_DEV_LOG(Artifacts, "Flushing ArtifactCollection at: ", folder.absolute().string(), "\n");

	std::vector<std::pair<std::string_view, base::RawView>> blobs;
	blobs.reserve(blob_artifacts.size());
	for (const auto& [name, _]: blob_artifacts) {
		const auto& data = blob_data[name];
		blobs.emplace_back(name.strView(), base::RawView{ data->data(), data->size() });
	}
	writeCacheFile(folder, CacheFile::Artc, formatArtc(blobs));
}

void artifacts::ArtifactCollection::updateOwnedList() {
	const auto              on_disk = readOwnedList(folder);
	std::vector<OwnedEntry> listed
	    = on_disk.has_value() ? on_disk->entries : std::vector<OwnedEntry>{};

	// What the list has to name: what it names already - other processes sharing this folder
	// may have added entries this one never loaded - and everything this collection holds.
	std::vector<OwnedEntry> candidates = listed;
	for (const auto& [name, _]: file_artifacts)
		candidates.push_back({ .kind = OWNED_FILE, .name = std::string(name.strView()) });
	for (const auto& [name, _]: sub_collections)
		candidates.push_back({ .kind = OWNED_COLLECTION, .name = std::string(name.strView()) });

	// A file whose write was killed has only its temporary file; the entry has to stay, or
	// nothing would own - and ever remove - that leftover.
	std::vector<std::string> file_names;
	for (const auto& entry: candidates)
		if (entry.kind == OWNED_FILE) file_names.push_back(entry.name);
	std::unordered_set<std::string> with_leftovers;
	for (const auto& temp_file: findTempFiles(folder, file_names)) {
		if_opt_some(targetOfTempFile(temp_file), target) {
			with_leftovers.insert(target.lexicallyNormal().string());
		}
	}

	std::unordered_set<std::string> kept_names;
	std::vector<OwnedEntry>         kept;
	for (auto& entry: candidates) {
		if (kept_names.contains(entry.name) || !isOwnable(folder, entry.name)) continue;
		// An entry whose file is gone (e.g. through `deleteFileArtifact`, or never written) has
		// nothing left to own.
		const auto path = entryPath(entry.name);
		if (path.targetKind() == fs::EntryKind::Missing
		    && !with_leftovers.contains(path.lexicallyNormal().string()))
			continue;
		kept_names.insert(entry.name);
		kept.push_back(std::move(entry));
	}

	// `kept` starts with what the list names and still owns. If that is all of the list, the
	// list only lacks the rest of `kept`, which is appended; otherwise it is rewritten.
	const bool nothing_to_drop = on_disk.has_value() && on_disk->canonical
	                          && kept.size() >= listed.size()
	                          && std::equal(listed.begin(), listed.end(), kept.begin());
	bool       all_listed      = true;
	if (nothing_to_drop)
		for (auto it = kept.begin() + std::ptrdiff_t(listed.size()); it != kept.end(); ++it)
			all_listed &= appendOwnedEntry(folder, *it);
	else
		writeCacheFile(folder, CacheFile::OwnedList, formatOwnedList(kept));

	if (!all_listed) return;
	for (auto& [name, stored]: file_artifacts)
		stored.listed |= kept_names.contains(std::string(name.strView()));
	for (auto& [name, collection]: sub_collections)
		collection->listed_in_parent |= kept_names.contains(std::string(name.strView()));
}

void artifacts::ArtifactCollection::writeBuildIdFile() {
	if (!flush_build_id) return;
	// Written directly rather than as a file artifact: it is the cache's own bookkeeping, like
	// the `.artc`, so it does not belong in the owned list.
	//
	// Losing it is self-correcting rather than dangerous: the next build finds no build id, says
	// so and removes the cached artifacts, which costs one full rebuild. So a failure only warns
	// and lets this build finish.
	writeCacheFile(folder, CacheFile::BuildId, BUILD_ID);
}

bool artifacts::ArtifactCollection::recordOwnedEntry(char kind, std::string_view name) {
	if (!isOwnable(folder, name)) return false;
	return appendOwnedEntry(folder, { .kind = kind, .name = std::string(name) });
}

std::expected<void, std::string> artifacts::ArtifactCollection::ensureFolder(bool lock_parent) {
	if (!parent.has_value()) {
		// The root's folder is the one the user chose; it is never made here.
		if (folder.targetKind() == fs::EntryKind::Directory) return {};
		return std::unexpected(folder.string() + ": the artifacts folder is gone");
	}
	auto& parent_collection = *parent.value();
	if (auto ready = parent_collection.ensureFolder(lock_parent); !ready.has_value()) return ready;

	// Recorded in the parent's list before the folder is made, like every other entry.
	const auto record = [&] {
		if (!listed_in_parent)
			listed_in_parent = parent_collection.recordOwnedEntry(OWNED_COLLECTION, name_in_parent);
	};
	if (lock_parent) {
		WithLock lock(parent_collection);
		record();
	} else {
		record();
	}

	if (folder.targetKind() == fs::EntryKind::Directory) return {};
	const auto created = fs::FileManager::createPhysicalFolder(folder.absolute());
	// Another build sharing the folder may have made it meanwhile.
	if (!created.has_value() && folder.targetKind() != fs::EntryKind::Directory)
		return std::unexpected(created.error());
	return {};
}

std::expected<fs::FilePath, std::string> artifacts::ArtifactCollection::prepareFileWrite(
	base::StrID artifact_name
) {
	if (auto ready = ensureFolder(true); !ready.has_value()) return std::unexpected(ready.error());

	WithLock lock(*this);
	// The artifact may have been removed since it was handed out; writing it brings it back.
	if (!file_artifacts.contains(artifact_name)) fileArtifactNewNoLock(artifact_name, false);
	auto& stored = *file_artifacts.atMaybe(artifact_name).value();
	if (!stored.listed) stored.listed = recordOwnedEntry(OWNED_FILE, artifact_name.strView());

	// A name such as `bin/app` puts the file in a folder of its own inside the collection. A
	// name that leads out of the collection is written where it asks to be, into a folder that
	// has to be there already.
	const auto& path = stored.artifact.path;
	if (staysInsideCollection(artifact_name.strView())
	    && path.parentPath().targetKind() != fs::EntryKind::Directory) {
		const auto created = fs::FileManager::createPhysicalFolder(path.parentPath());
		// Another build sharing the folder may have created it meanwhile.
		if (!created.has_value() && path.parentPath().targetKind() != fs::EntryKind::Directory)
			return std::unexpected(created.error());
	}
	return tempPathFor(path);
}

////////////////////////// NO LOCK INTERNALS //////////////////////////

fs::FilePath artifacts::ArtifactCollection::entryPath(std::string_view name) const {
	// An output can be asked for anywhere, e.g. `--output-file-name /abs/path/app` from `duck`:
	// such a name is its own path. It is never owned (see `staysInsideCollection`), so the cache
	// writes it but does not remove it later.
	fs::FilePath path{ std::string(name) };
	if (!path.isRelative()) return path;
	return folder / path;
}

Ref<artifacts::ArtifactCollection> artifacts::ArtifactCollection::subCollectionNewNoLock(
	base::StrID collection_name, bool listed
) {
	CORE_ASSERT(
		!sub_collections.contains(collection_name), "Sub-collection with this name already exists"
	);
	// Only in memory: the folder is made when something is written to the collection (see
	// `ensureFolder`).
	auto collection                = Box<ArtifactCollection>::fromPointer(new ArtifactCollection(
		entryPath(collection_name.strView()), this, std::string(collection_name.strView())
	));
	collection->listed_in_parent   = listed;
	Ref<ArtifactCollection> result = collection.refMut();
	sub_collections.put(collection_name, std::move(collection));
	return result;
}

artifacts::FileArtifact artifacts::ArtifactCollection::fileArtifactNewNoLock(
	base::StrID artifact_name, bool listed
) {
	CORE_ASSERT(!file_artifacts.contains(artifact_name), "Duplicated file artifact");
	// Recorded in the list when it is written (see `prepareFileWrite`), not here: an artifact
	// that is never written has nothing on disk to own.
	FileArtifact artifact{
		.parent = this,
		.name   = artifact_name,
		// Absolute: the path is handed to tools and recorded in debug info, which must not depend
		// on the working directory.
		.path = entryPath(artifact_name.strView()).absolute(),
	};
	file_artifacts.put(artifact_name, StoredFile{ .artifact = artifact, .listed = listed });
	return artifact;
}

base::Optional<artifacts::FileArtifact> artifacts::ArtifactCollection::findAndMarkUsedNoLock(
	base::StrID artifact_name
) {
	auto maybe_artifact = file_artifacts.atMaybe(artifact_name);
	if (!maybe_artifact.has_value()) return {};
	FileArtifact artifact = maybe_artifact.value()->artifact;

	const auto touched = fs::FileManager::touchExistingFile(artifact.path);
	if (!touched.has_value()) {
		// Only a file that is gone - e.g. removed by another build - is a miss. One that merely
		// cannot be marked as used (a read-only mount, no write permission) is still a valid
		// cache entry; at worst it is removed early as unused, and rebuilt.
		if (artifact.path.targetKind() == fs::EntryKind::Missing) {
			file_artifacts.erase(artifact_name);
			return {};
		}
		CORE_DEV_LOG(Artifacts, "Could not mark an artifact as used: ", touched.error(), "\n");
	}
	return artifact;
}

bool artifacts::ArtifactCollection::deleteFileArtifactNoLock(base::StrID artifact_name) {
	auto maybe_artifact = file_artifacts.atMaybe(artifact_name);
	if (!maybe_artifact.has_value()) return false;
	const auto removed = fs::FileManager::removeEntry(maybe_artifact.value()->artifact.path);
	if (!removed.has_value()) {
		// Still on disk, so still ours: keep it, and the list keeps naming it.
		logger::reportFileFailure(
			logger::FileFailure::Warning, "remove an artifact", removed.error()
		);
		return false;
	}
	file_artifacts.erase(artifact_name);
	return removed.value();
}

artifacts::BlobArtifact artifacts::ArtifactCollection::blobArtifactNewNoLock(
	base::StrID artifact_name
) {
	CORE_ASSERT(!blob_artifacts.contains(artifact_name), "Duplicated blob artifact");
	BlobArtifact blob{ .parent = this, .name = artifact_name };
	blob_artifacts.put(artifact_name, blob);
	blob_data.put(artifact_name, makeBox<Bytes>());
	return blob;
}
