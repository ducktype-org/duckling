// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <concurrent/base/locks/atomic_flag_spinlock.hpp>
#include <timer/timer.hpp>

#include <base/collections/hashmap.hpp>
#include <base/collections/optional.hpp>
#include <base/misc/raw_view.hpp>
#include <base/pointers/box.hpp>
#include <base/types/ok_bad.hpp>

#include <filesystem/atomic_file.hpp>
#include <filesystem/file.hpp>
#include <string_id/string_id.hpp>

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace artifacts {
	/**
	 * @brief A collection of bytes.
	 * @note `byte` cannot be read-only, because `std::vector<const byte>` does not compile.
	 */
	using Bytes = const std::vector<byte>;

	class ArtifactCollection;

	/**
	 * @brief Represents an artifact that maps to a file, e.g. an object file produced by the
	 * compiler.
	 *
	 * @note This type is intentially simple and copyable, think of it as a File-ID.
	 *
	 * \parallel Builds of the same module or package, in this process or in others sharing the
	 * folder, can write the same file artifact at once. Each write is atomic (see `write`), so
	 * the file is always one whole version of it: the last write wins.
	 */
	struct FileArtifact final {
		const Ref<ArtifactCollection> parent;
		const base::StrID             name;

		/**
		 * @brief Where this artifact's file is: for reading it, or for handing it to a tool that
		 * reads it. The file exists once it has been written; a new artifact is a place in the
		 * cache, already recorded as the cache's (see `ArtifactCollection::fileArtifactAtOrNew`),
		 * whose folder is there. The file is written only through `write` or `beginWrite`.
		 */
		const fs::FilePath path;

		/**
		 * @brief Writes `content` as this artifact's file.
		 *
		 * The write is atomic (see `fs::AtomicFile`): another build sharing the folder never
		 * reads a part of the file, and a failed write keeps the previous one. A build killed
		 * midway leaves only a temporary file, which the cleanup knows to remove: the artifact was
		 * recorded as the cache's when it was made.
		 *
		 * @return Nothing on success, or a message describing why the file could not be written.
		 */
		[[nodiscard]]
		std::expected<void, std::string> write(std::span<const byte> content) const;

		/**
		 * @brief `write` for text, e.g. a dump or a stream's buffer.
		 */
		[[nodiscard]]
		std::expected<void, std::string> write(std::string_view content) const {
			return write(std::as_bytes(std::span(content)));
		}

		/**
		 * @brief Starts writing this artifact's file by a tool that creates the file itself, such
		 * as a linker: the tool writes `tempPath()` of the result, and `commit` puts the file in
		 * place, or `discard` gives it up. Gives the same guarantees as `write`.
		 */
		[[nodiscard]]
		fs::AtomicFile beginWrite() const;
	};

	/**
	 * @brief Represents an artifact, that can be represented as bytes, e.g. result of a query that
	 * returns an int.
	 *
	 * @note This type is intentially simple and copyable, think of it as a Blob-ID.
	 *
	 * @note Methods call on this object are thread safe, but there is no synchronization beyond
	 * that. If threads are writing to the blob, while someone is reading content by using the view
	 * from `getDataView`, it will result in a race condition.
	 */
	struct BlobArtifact final {
		const Ref<ArtifactCollection> parent;
		const base::StrID             name;

		/**
		 * @brief Sets blob's data.
		 * @note Invalidates current blob's data pointers.
		 */
		void setData(const byte* ptr, usize n_bytes);

		/**
		 * @brief Gets blob's data.
		 * @note Data pointers can be invalidated by calls to `setData`.
		 * @note To read the bytes back as an object, see artifacts::getData in
		 * <artifacts/typed_data.hpp>.
		 */
		[[nodiscard]] base::RawView getDataView() const;
	};

	/**
	 * @brief Represents an artifact group. (It basically maps to a directory.).
	 * All collections can be modified independently (because as of now there is no state hashing).
	 */
	class ArtifactCollection final {
	public:
		/**
		 * @brief Name of the file (stored inside the root collection's directory) that holds the
		 * compiler build id that produced the artifacts.
		 */
		static constexpr std::string_view BUILD_ID_FILE = ".build_id";

		/**
		 * @brief Name of the file, kept in every collection's directory, that lists the file
		 * artifacts and sub-collections this collection created there.
		 *
		 * The artifacts folder is chosen by the user and may well be a folder with their own
		 * files in it (`-a .`), so the cache never assumes that what it finds there is its own.
		 * Only what this list names is ever loaded as an artifact or removed when the cache is
		 * cleared; everything else is left alone. The list cannot be replaced by a marker inside
		 * each artifact, because some artifacts are files whose format is not ours to extend:
		 * executables, archives, object files, LLVM IR.
		 *
		 * An entry is never owned if it leads out of the directory (absolute, `..`) or back to
		 * the directory itself (`.`).
		 *
		 * Symbolic links follow one rule: above a collection's folder they are the user's, below
		 * it the cache never goes through one.
		 *  - The artifacts folder itself, and every folder on the way to it, may be reached
		 *    through links (`-a` given as a link, a linked `/home`), and are followed like any
		 *    path.
		 *  - Below it the compiler creates no links, so a part of an entry's path that is a link -
		 *    or that cannot be checked - means the entry is not the cache's: such an entry is not
		 *    loaded, not removed by the cleanup, and cannot be made (`fileArtifactAtOrNew` and
		 *    `subCollectionAtOrNew` fail), so nothing is ever written where the link points. The
		 *    module tree builder skips links among source files the same way.
		 *  - Writing a file never follows a link at the file itself either: the file is replaced
		 *    by a rename (see `fs::AtomicFile`), and removing one removes the link, not its target
		 *    (see `fs::FileManager::removeEntry`).
		 *
		 * Format: the header line `duckling-artifacts 1`, then one entry per line - `f <name>`
		 * for a file artifact, `c <name>` for a sub-collection.
		 */
		static constexpr std::string_view OWNED_LIST_FILE = ".duck_artifacts";

		/**
		 * @brief Constructs ArtifactCollection, looks into `root` and restores previously saved
		 * `ArtifactCollection`s at `root` (if any).
		 *
		 * If the build id stored at `root/.build_id` is missing or does not match the current
		 * compiler's build id, the artifacts the cache owns there are removed before loading
		 * (controlled by the compile-time flag `artifacts::CHECK_BUILD_ID`).
		 */
		explicit ArtifactCollection(fs::FilePath root);

		ArtifactCollection(const ArtifactCollection&)            = delete;
		ArtifactCollection(ArtifactCollection&&)                 = delete;
		ArtifactCollection& operator=(const ArtifactCollection&) = delete;
		ArtifactCollection& operator=(ArtifactCollection&&)      = delete;

		///////////////////////// GENERAL OPERATIONS ///////////////////////

		/**
		 * @brief Flushes ArtifactCollection tree data to the disk.
		 */
		void flush();

		/**
		 * @brief Removes the file artifacts of this collection and of its sub-collections that
		 * have not been written or looked up (see `fileArtifactAtMaybe`) for `max_age`.
		 *
		 * This is how a cache shared by several builds is kept from growing forever. Every build
		 * marks what it uses, so whatever any build still needs is fresh, and only what none of
		 * them has touched for `max_age` is removed - no build has to know what the others are
		 * building. `max_age` should therefore be far longer than any build takes.
		 *
		 * @return How many file artifacts were removed.
		 */
		usize removeFileArtifactsUnusedFor(timer::Duration max_age);

		/**
		 * @brief Removes the temporary files, older than `max_age`, that killed writes left of
		 * this collection's files and of its sub-collections' files.
		 *
		 * Every file is written to `<name>.<random>.tmp` next to it and renamed into place (see
		 * `FileArtifact::write`). A process killed meanwhile - e.g. Ctrl+C
		 * during linking - leaves that file behind, and nothing else would ever remove it.
		 * `max_age` keeps the files of writes still in progress in other builds sharing the
		 * folder, so it should be far longer than any single write takes.
		 *
		 * @return How many temporary files were removed.
		 */
		usize removeTemporaryFilesOlderThan(timer::Duration max_age);

		/////////////////////////// SUB COLLECTIONS /////////////////////////

		/**
		 * @brief Returns the sub-collection `collection_name`, or makes a new one: records it in
		 * this collection's `OWNED_LIST_FILE` and creates its folder, before it is returned. So
		 * every collection has its folder on disk, recorded as the cache's.
		 *
		 * @return The collection, or a message describing why it cannot be made: its folder
		 * cannot be created or recorded (no permission, a full disk), or it would be reached
		 * through a symbolic link inside this collection (see `OWNED_LIST_FILE`).
		 */
		[[nodiscard]]
		std::expected<Ref<ArtifactCollection>, std::string> subCollectionAtOrNew(
			base::StrID collection_name
		);

		base::Optional<Ref<ArtifactCollection>> subCollectionAtMaybe(base::StrID collection_name);

		/////////////////////////// FILE ARTIFACTS /////////////////////////

		/*
		 * Every lookup below that hands out an existing file artifact also marks it as used:
		 * it sets the file's modification time to now. That is what keeps the artifact from
		 * being removed by `removeFileArtifactsUnusedFor`, in this build or in any other build
		 * sharing the folder - so there is no way to use an artifact without marking it. A file
		 * that cannot be marked (e.g. on a read-only mount) is still handed out.
		 */

		/**
		 * @brief Returns the file artifact `artifact_name`, marked as used, or makes a new one:
		 * records it in `OWNED_LIST_FILE` and creates its folder, for a name such as `bin/app`.
		 * Meant for writing (see `FileArtifact::write`).
		 *
		 * So every file artifact is recorded as the cache's before its file is ever written. A
		 * name that leads out of the collection, such as an absolute output name, is the
		 * exception: it is written where it asks to be, into a folder that has to be there, and
		 * never recorded or removed.
		 *
		 * @return The artifact, or a message describing why it cannot be made: it cannot be
		 * recorded or its folder created, or it would be reached through a symbolic link inside
		 * this collection (see `OWNED_LIST_FILE`).
		 */
		[[nodiscard]]
		std::expected<FileArtifact, std::string> fileArtifactAtOrNew(base::StrID artifact_name);

		/**
		 * @brief Looks up a file artifact, e.g. a previous build's output that is still up to
		 * date, and marks it as used.
		 *
		 * @return The artifact, or nothing if it is not in the collection or its file is gone
		 * (e.g. removed by another build). Either way, the caller has a cache miss.
		 */
		base::Optional<FileArtifact> fileArtifactAtMaybe(base::StrID artifact_name);

		/**
		 * @brief Removes a file artifact and its file.
		 * @return True if it was removed. A file that cannot be removed is reported to the user,
		 * and the artifact is then kept.
		 */
		bool deleteFileArtifact(base::StrID artifact_name);

		/////////////////////////// BLOB ARTIFACTS /////////////////////////

		/**
		 * @brief Returns the blob artifact `artifact_name`, or a new, empty one if it is not
		 * there.
		 */
		BlobArtifact blobArtifactAtOrNew(base::StrID artifact_name);

		base::Optional<BlobArtifact> blobArtifactAtMaybe(base::StrID artifact_name) const;

		/////////////////////////// PRIVATE /////////////////////////

	private:
		// A blob's data is set and read through the blob itself.
		friend struct BlobArtifact;

		void setBlobData(const BlobArtifact& blob, const byte* ptr, usize n_bytes);

		base::RawView getBlobDataView(const BlobArtifact& blob) const;

		/////////////////// NO LOCK INTERNAL API ///////////////////
		// Called with the collection's lock held, or from the constructor.

		/**
		 * @brief Makes a new sub-collection: see `subCollectionAtOrNew`.
		 */
		std::expected<Ref<ArtifactCollection>, std::string> subCollectionNewNoLock(
			base::StrID collection_name
		);

		/**
		 * @brief Attaches a sub-collection `OWNED_LIST_FILE` names and whose folder is there.
		 */
		Ref<ArtifactCollection> attachSubCollectionNoLock(base::StrID collection_name);

		/**
		 * @brief Makes a new file artifact: see `fileArtifactAtOrNew`.
		 */
		std::expected<FileArtifact, std::string> fileArtifactNewNoLock(base::StrID artifact_name);

		/**
		 * @brief Attaches a file artifact `OWNED_LIST_FILE` names and whose file is there.
		 */
		FileArtifact attachFileArtifactNoLock(base::StrID artifact_name);

		/**
		 * @brief The path of a new entry `name`, or a message describing why it cannot be one:
		 * an entry inside this collection must not be reached through a symbolic link.
		 */
		[[nodiscard]] std::expected<fs::FilePath, std::string> newEntryPath(
			std::string_view name
		) const;

		/**
		 * @brief Finds the file artifact `artifact_name` and marks it as used: sets its file's
		 * modification time to now. Never throws.
		 *
		 * @return The artifact - also when its file is there but cannot be marked (e.g. a
		 * read-only mount). Nothing if there is no such artifact, or if its file is gone (e.g.
		 * removed by another build); a gone file's artifact is forgotten.
		 */
		base::Optional<FileArtifact> findAndMarkUsedNoLock(base::StrID artifact_name);

		bool deleteFileArtifactNoLock(base::StrID artifact_name);

		BlobArtifact blobArtifactNewNoLock(base::StrID artifact_name);

		///////////////////////// OBJECT STATE //////////////////////


		const fs::FilePath folder;

		mutable concurrent::AtomicFlagSpinlock lock;

		/**
		 * @brief RAII struct for locking the collection.
		 */
		struct WithLock final {
			const ArtifactCollection& collection;

			WithLock(const ArtifactCollection& collection): collection(collection) {
				collection.lock.lock();
			}

			~WithLock() { collection.lock.unlock(); }
		};

		/**
		 * @name  Artifacts storage
		 * @brief Global artifacts hierarchy for build/query outputs (files and blobs), persisted to
		 * disk.
		 * \parallel Written by CompileModule and other driver operations; concurrent writes can race.
		 * @note Accessed by \ref getRootCollection and \ref setRootCollection
		 * @{
		 */
		base::HashMap<base::StrID, FileArtifact> file_artifacts;
		base::HashMap<base::StrID, BlobArtifact> blob_artifacts;
		base::HashMap<base::StrID, Box<Bytes>>   blob_data;

		/**
		 * Box, because we may need stable refs. Cannot be base::HashMap, because we are using
		 * a private constructor of collection.
		 */
		base::HashMap<base::StrID, Box<ArtifactCollection>> sub_collections;
		/**
		 * @}
		 */

		const base::Optional<Ref<ArtifactCollection>> parent;


		/**
		 * True if the build_id was not present or was invalid
		 * and we need to create or override it, false if it was valid.
		 */
		bool flush_build_id = true;

		/**
		 * @brief Writes this collection's `.artc` and brings its `OWNED_LIST_FILE` in line, then
		 * does the same for every sub-collection, each under its own lock.
		 *
		 * Locks are taken from the root down, never up - the order `removeFileArtifactsUnusedFor`
		 * takes them in too - so that two such calls cannot wait for each other.
		 * @note Called with this collection's lock held.
		 */
		void flushDown();

		/**
		 * @brief Writes this collection's blob cache to its `.artc` file, atomically; a failure
		 * is reported, not fatal.
		 *
		 * The atomic write matters more than it looks: a torn `.artc` next to a *matching*
		 * `.build_id` is not cleared by the build-id check, so every later build in that
		 * directory would find it torn and drop the whole cache.
		 */
		void writeArtcFile() const;

		/**
		 * @brief Brings this collection's `OWNED_LIST_FILE` in line with what is on disk: it has
		 * to name every owned entry that is still there, and should name nothing else.
		 *
		 * Entries are appended when they are made, so usually the list is right already and is
		 * left as it is. Entries it misses - e.g. lost to another build's rewrite - are appended.
		 * Only a list that names entries whose file is gone (e.g. through `deleteFileArtifact`)
		 * or names one twice is rewritten, atomically, so that it does not grow without bound.
		 * An entry stays while a killed write's temporary file is left of its file: the entry
		 * owns that file too.
		 *
		 * An entry another process appends between a rewrite's read and its rename is lost.
		 * That process restores it on its own flush; if it is killed first, the file is left
		 * on disk unowned: never removed by mistake, and recorded again when it is next made.
		 */
		void updateOwnedList();

		/**
		 * @brief Appends `name` to `OWNED_LIST_FILE`.
		 *
		 * Called before the entry is created on disk, so that even a build killed right after
		 * leaves nothing behind that the next cleanup would not know about.
		 *
		 * @param kind `'f'` for a file artifact, `'c'` for a sub-collection.
		 * @return Nothing on success, or a message describing why it could not be recorded.
		 */
		[[nodiscard]]
		std::expected<void, std::string> recordOwnedEntry(char kind, std::string_view name);

		/**
		 * @brief Constructs a sub-collection of `parent_collection`, kept in the existing folder
		 * `path`, and loads what is saved there.
		 */
		ArtifactCollection(fs::FilePath path, Ref<ArtifactCollection> parent_collection);

		/**
		 * @brief If the stored build id at `<folder>/.build_id` differs from the current
		 * compiler's `artifacts::BUILD_ID`, or the file is missing entirely, removes the
		 * artifacts the cache owns in `folder` (see `OWNED_LIST_FILE`) and, if there were any,
		 * logs a user-visible message.
		 */
		void validateOrWipeBuildId();

		/**
		 * @brief Removes from disk what the cache owns in `folder` - the same as `removeCache` -
		 * and empties this collection in memory, so the build carries on from an empty cache.
		 *
		 * Entries it fails to remove are reported as warnings and skipped: a cache that cannot
		 * be cleared is not worth stopping the build for.
		 */
		void removeOwnedFilesAndReset();

		/**
		 * @brief Gives up on the cache in `folder`: tells the user why and removes it with
		 * `removeOwnedFilesAndReset`.
		 *
		 * @param what_is_wrong Fills in "The artifacts cache at '<path>' <what_is_wrong>.", e.g.
		 * "is corrupted".
		 */
		void resetUnusableCache(std::string_view what_is_wrong);

		/**
		 * @brief Writes the current `artifacts::BUILD_ID` to `<folder>/.build_id`.
		 * This function should be called only on the root collection.
		 */
		void writeBuildIdFile();

		/**
		 * @brief Restores the blobs from the `.artc` file, and attaches the file artifacts and
		 * sub-collections that `OWNED_LIST_FILE` names and that are still on disk. Nothing else
		 * in `folder` is attached.
		 */
		void loadData();

		/**
		 * @brief The path of the entry `name`: inside this collection's folder for a relative
		 * name. An absolute name, e.g. from `--output-file-name /abs/app`, is its own path.
		 */
		[[nodiscard]] fs::FilePath entryPath(std::string_view name) const;
	};

	/**
	 * @brief What `removeCache` did.
	 */
	struct CacheRemoval final {
		enum class Outcome {
			/** @brief Everything the cache owned is gone. */
			Removed,
			/** @brief The folder is missing, or holds nothing of the cache's (no list). */
			NothingToRemove,
			/** @brief The path is not a folder. */
			NotAFolder,
			/**
			 * @brief Something owned could not be removed; that was reported to the user, and
			 * the rest was removed anyway.
			 */
			Incomplete,
		};

		Outcome outcome;

		/**
		 * @brief The sentence for the user, e.g. what `duckc clean` prints.
		 */
		std::string message;

		/**
		 * @brief Whether the cache could not be removed, e.g. `duckc clean` exits with an error.
		 */
		[[nodiscard]] bool failed() const {
			return outcome == Outcome::NotAFolder || outcome == Outcome::Incomplete;
		}
	};

	/**
	 * @brief Removes the whole cache at `root`: every artifact and sub-collection it owns (see
	 * `ArtifactCollection::OWNED_LIST_FILE`), and its own bookkeeping files. Nothing else in
	 * `root` is touched, so pointing it at a folder of the user's own files is safe. Meant for an
	 * explicit request such as `duckc clean`; a build using `root` at the same time loses its
	 * cache and can fail.
	 */
	[[nodiscard]] CacheRemoval removeCache(const fs::FilePath& root);
}
