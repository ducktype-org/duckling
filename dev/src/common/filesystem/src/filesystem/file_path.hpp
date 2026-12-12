// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <timer/timer.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/stringifyable_enum.hpp>
#include <base/pointers/ref.hpp>

#include <filesystem/vfs.hpp>

#include <expected>
#include <filesystem>
#include <string>
#include <type_traits>
#include <vector>

/**
 * @brief Represents the type of a file path.
 */
MAKE_STRINGIFYABLE_ENUM(fs, u64, PathType,
	Physical,   ///< Physical path on the filesystem.
	Virtual,    ///< Virtual path in the virtual filesystem.
	Relative   ///< Relative path.
);

namespace fs {
	/**
	 * @brief What a path names on disk, as `FilePath::entryKind` finds it.
	 */
	enum class EntryKind {
		/** @brief Nothing is there. */
		Missing,
		/** @brief A regular file. */
		File,
		/** @brief A directory. */
		Directory,
		/** @brief A symbolic link - the link itself, wherever it points. */
		Symlink,
		/** @brief Something else, e.g. a device or a socket. */
		Other,
		/**
		 * @brief It cannot be checked, e.g. a folder on the way has no read permission.
		 * Whatever is there may be anything, including something that is not ours to touch.
		 */
		Unknown,
	};

	/**
	 * @class FilePath
	 * @brief Abstract wrapper over std::filesystem::path with safe path operations.
	 *
	 * Provides a safe interface for path manipulation across different filesystem types
	 * without performing canonicalization operations. Supports conversion between
	 * virtual and physical paths.
	 */
	class FilePath {
	private:
		std::filesystem::path path;
		PathType              type;
		/// The VFS this path resolves against; set if and only if `type == PathType::Virtual`.
		base::Optional<base::Ref<VFS>> vfs;

		/**
		 * @brief Determines the path type based on the path string.
		 * @param path_str The path string to analyze.
		 * @return The determined PathType.
		 */
		static PathType determinePathType(const std::filesystem::path& path);

		/**
		 * @brief Returns the VFS binding a freshly classified path of `type` should carry.
		 */
		static base::Optional<base::Ref<VFS>> defaultVfsFor(PathType type);

		/**
		 * @brief Builds a path with an explicitly chosen type and VFS binding.
		 */
		FilePath(std::filesystem::path path, PathType type, base::Optional<base::Ref<VFS>> vfs):
			  path(std::move(path)),
			  type(type),
			  vfs(vfs) {}

	public:
		FilePath(const FilePath&)            = default;
		FilePath(FilePath&&)                 = default;
		FilePath& operator=(const FilePath&) = default;
		FilePath& operator=(FilePath&&)      = default;
		~FilePath()                          = default;

		/**
		 * @brief Constructor binding a virtual path to an explicit VFS instance.
		 * @note FilePath itself is excluded: it converts to std::filesystem::path, so without
		 * this the template would outrank the copy constructor for a non-const lvalue and
		 * silently change the VFS of the path for example.
		 * @param path_like The path-like object to construct from; must be a virtual path.
		 * @param vfs The vfs of the path. If empty and the path is virtual,
		 * then chooses the default VFS instance.
		 */
		template<typename T>
		requires std::is_convertible_v<T, std::filesystem::path>
		          && (!std::is_same_v<std::remove_cvref_t<T>, FilePath>)
		FilePath(T&& path_like, base::Optional<base::Ref<VFS>> vfs = {}):
			  path(std::forward<T>(path_like)),
			  type(determinePathType(path)),
			  vfs(type == PathType::Virtual && vfs.has_value() ? vfs : defaultVfsFor(type)) {}

		/**
		 * @brief Gets the VFS this path resolves against, empty for non-virtual paths.
		 */
		[[nodiscard]] const base::Optional<base::Ref<VFS>>& getVfs() const noexcept { return vfs; }

		/**
		 * @brief Gets the underlying std::filesystem::path.
		 * @return The filesystem path.
		 */
		[[nodiscard]] const std::filesystem::path& getPath() const noexcept { return path; }

		/**
		 * @brief Gets the path type.
		 * @return The PathType of this path.
		 */
		[[nodiscard]] PathType getType() const noexcept { return type; }

		/**
		 * @brief Gets the string representation of the path.
		 * @return String representation of the path.
		 */
		[[nodiscard]] std::string string() const { return path.string(); }

		/**
		 * @brief Gets the string view representation of the path.
		 * @return String view representation of the path.
		 */
		[[nodiscard]] std::string_view strView() const { return path.c_str(); }

		/**
		 * @brief Gets the generic string representation of the path.
		 * @return Generic string representation of the path.
		 */
		[[nodiscard]] std::string genericString() const { return path.generic_string(); }

		/**
		 * @brief Gets the native string representation of the path.
		 * @return Native string representation of the path.
		 */
		[[nodiscard]] std::string native() const { return path.native(); }

		/**
		 * @brief Gets the name component of the path (filename for files, directory name for
		 * directories).
		 * @return String representing the name.
		 */
		[[nodiscard]] std::string name() const {
			return std::filesystem::absolute(path).filename();
		}

		/**
		 * @brief Gets the parent path.
		 * @return FilePath representing the parent directory.
		 */
		[[nodiscard]] FilePath parentPath() const { return { path.parent_path(), type, vfs }; }

		/**
		 * @brief Gets the file extension.
		 * @return String representing the file extension.
		 */
		[[nodiscard]] std::string extension() const { return path.extension().string(); }

		/**
		 * @brief The last part of the path as written - empty for a path ending with a
		 * separator. Unlike `name`, nothing is resolved against the working directory.
		 */
		[[nodiscard]] std::string fileName() const { return path.filename().string(); }

		/**
		 * @brief Gets the stem (filename without extension).
		 * @return String representing the stem.
		 */
		[[nodiscard]] std::string stem() const { return path.stem().string(); }

		/**
		 * @brief Gets the canonical path: absolute, with every symlink, `.` and `..` resolved.
		 * @note The path must not be virtual.
		 * @return The canonical path, or a message describing why it could not be resolved (e.g.
		 * the path does not exist).
		 */
		[[nodiscard]] std::expected<FilePath, std::string> canonical() const;

		/**
		 * @brief Checks if the path is a symbolic link. The link itself is checked, not its
		 * target.
		 * @return True if the path is a symbolic link; false otherwise, also when it cannot be
		 * checked.
		 */
		[[nodiscard]] bool isSymlink() const;

		/**
		 * @brief Finds what this path names. A symbolic link is reported as a link, not followed.
		 *
		 * The predicates `exists`, `isDirectory` and the like answer false when a path cannot
		 * be checked, which is right for deciding whether to try an operation - the operation
		 * then reports what is wrong. Code deciding whether it may remove or replace something
		 * uses this instead: a `switch` over the result has to handle `EntryKind::Unknown`.
		 */
		[[nodiscard]] EntryKind entryKind() const;

		/**
		 * @brief Checks whether `relative`, joined to this path, goes through a symbolic link at
		 * any of its parts - not only the last one.
		 *
		 * The system follows a symlink in the middle of a path silently, so `link/file` with
		 * `link` pointing elsewhere names a file somewhere else entirely, although the file itself
		 * is not a link. Parts that do not exist are not links. A part that cannot be checked
		 * (see `EntryKind::Unknown`) counts as one: the answer is used to decide whether the
		 * path is safe to remove.
		 *
		 * @param relative A relative path below this one.
		 */
		[[nodiscard]] bool passesThroughSymlink(const FilePath& relative) const;

		/**
		 * @brief Safely joins this path with another FilePath.
		 * @param other The FilePath to join.
		 * @return New FilePath with the joined path.
		 */
		[[nodiscard]] FilePath join(const FilePath& other) const;

		/**
		 * @brief Operator/ for FilePath joining.
		 * @param other The FilePath to join.
		 * @return New FilePath with the joined path.
		 */
		[[nodiscard]] FilePath operator/(const FilePath& other) const;

		/**
		 * @brief Converts this path to a virtual path.
		 * @note Only physical paths can be converted to virtual paths.
		 * @param target The virtual filesystem the resulting path resolves against.
		 * @return FilePath representing the virtual path.
		 * @throws CORE_PANIC if the path is already virtual or conversion fails.
		 */
		[[nodiscard]] FilePath toVirtualPath(base::Ref<VFS> target = VFS::getInstance()) const;

		/**
		 * @brief Converts this virtual path to a physical path.
		 * This replaces the vfs root directory of the path
		 * with the physical filesystem root directory.
		 * @return FilePath representing the physical path.
		 * @throws CORE_PANIC if the path is not virtual or conversion fails.
		 */
		[[nodiscard]] FilePath toPhysicalPath() const;

		/**
		 * @brief Checks if this path is virtual.
		 * @return True if the path is virtual, false otherwise.
		 */
		[[nodiscard]] bool isVirtual() const noexcept { return type == PathType::Virtual; }

		/**
		 * @brief Checks if this path is physical.
		 * @return True if the path is physical, false otherwise.
		 */
		[[nodiscard]] bool isPhysical() const noexcept { return type == PathType::Physical; }

		/**
		 * @brief Checks if this path points inside the system's temporary directory.
		 *
		 * Being temporary is a property of *where* a path is, not of what kind of path it is:
		 * the temp directory is an ordinary part of the physical filesystem, so such a path is
		 * `PathType::Physical` and every physical operation works on it. Use this only to ask
		 * whether the system may reclaim the file - never to decide how to create or write it.
		 *
		 * @return True if the path lies in the system temp directory, false otherwise.
		 */
		[[nodiscard]] bool isTemporary() const;

		/**
		 * @brief Makes this path absolute without canonicalization.
		 * @note the RelativePath type will be changed to Physical.
		 * This will affect only Relative paths; other types remain unchanged.
		 * @return FilePath representing the absolute path.
		 */
		[[nodiscard]] FilePath absolute() const;

		/**
		 * @brief Removes redundant `.` and `..` components without touching the filesystem.
		 * @return FilePath representing the normalized path.
		 */
		[[nodiscard]] FilePath lexicallyNormal() const;

		/**
		 * @brief Returns the same virtual path bound to a different VFS instance.
		 */
		[[nodiscard]] FilePath withVfs(base::Ref<VFS> other) const {
			CORE_ASSERT(
				type == PathType::Virtual, "Only virtual paths can be rebound: " + path.string()
			);
			return { path, type, other };
		}

		/**
		 * @brief Checks if the path is absolute.
		 * @note Virtual paths are always considered absolute; Relative ones never are.
		 * @return True if the path is absolute, false otherwise.
		 */
		[[nodiscard]] bool isAbsolute() const noexcept;

		/**
		 * @brief Checks if the path is relative.
		 * @note Virtual paths are never considered relative.
		 * @return True if the path is relative, false otherwise.
		 */
		[[nodiscard]] bool isRelative() const noexcept { return !isAbsolute(); }

		/**
		 * @brief Checks if the path is empty.
		 * @return True if the path is empty, false otherwise.
		 */
		[[nodiscard]] bool empty() const noexcept { return path.empty(); }

		/**
		 * @brief Checks if the path has a root (`/`, or e.g. `C:` on Windows). Unlike
		 * `isAbsolute`, which goes by the path's type, this is purely about how the path is
		 * written: on Windows `\dir` and `C:dir` have a root but are not absolute. Either way
		 * such a path does not stay inside the folder it is joined to.
		 */
		[[nodiscard]] bool hasRoot() const { return path.has_root_path(); }

		/**
		 * @brief The parts of the path as written, e.g. `{"a", "..", "b"}` for `a/../b`. A path
		 * ending with a separator has an empty last part.
		 */
		[[nodiscard]] std::vector<std::string> parts() const;

		/**
		 * @brief Checks if the path exists.
		 * @return True if the path exists; false otherwise, also when it cannot be checked.
		 */
		[[nodiscard]] bool exists() const;

		/**
		 * @brief Checks if the path points to an existing regular file.
		 * @return True if the path is a regular file, false otherwise (a directory, a special
		 * file, a path that does not exist, or one that cannot be checked).
		 */
		[[nodiscard]] bool isRegularFile() const;

		/**
		 * @brief Checks if the path points to an existing directory.
		 * @return True if the path is a directory; false otherwise, also when it cannot be
		 * checked.
		 */
		[[nodiscard]] bool isDirectory() const;

		/**
		 * @brief How long ago the file at this path was last modified.
		 * @note The path must not be virtual.
		 * @return The time since the last modification, or a message describing why it could not
		 * be read (e.g. the file does not exist).
		 */
		[[nodiscard]] std::expected<timer::Duration, std::string> timeSinceModified() const;

		[[nodiscard]] std::string uri() const;

		/**
		 * Returns the default temporary directory as a FilePath.
		 */
		[[nodiscard]] static FilePath getDefaultTempDirectoryPath();

		// Comparison operators
		auto operator<=>(const FilePath& other) const {
			CORE_ASSERT(
				(path != other.path) || (type == other.type),
				"FilePath differ in exactly one of type/path, this should never happen"
			);
			if (auto cmp = path <=> other.path; cmp != std::strong_ordering::equal) return cmp;
			return vfsHandle() <=> other.vfsHandle();
		}

		auto operator==(const FilePath& other) const {
			CORE_ASSERT(
				(path != other.path) || (type == other.type),
				base::strConcat(
					"FilePath differ in exactly one of type/path, this should never happen: ",
					path.string(),
					" vs ",
					other.path.string(),
					" (type: ",
					type,
					" vs ",
					other.type,
					")"
				)
			);
			return path == other.path && vfsHandle() == other.vfsHandle();
		}

		/**
		 * @brief Returns the bound VFS as a raw pointer, null when unbound.
		 */
		[[nodiscard]] const VFS* vfsHandle() const noexcept {
			return vfs.has_value() ? vfs.value().get() : nullptr;
		}

		// Conversion to std::filesystem::path
		operator std::filesystem::path() const { return path; }
	};
}

/**
 * @brief Hashes a path together with the VFS instance it is bound to.
 */
template<>
struct std::hash<fs::FilePath> final {
	usize operator()(const fs::FilePath& key) const;
};
