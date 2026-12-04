// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "archive.hpp"

#include <global_state/global_logger.hpp>
#include <llvm_helpers/llvm_helpers.hpp>
#include <time_stats/time_stats.hpp>

#include <base/config/target_info.hpp>

#include <diagnostic/logger.hpp>
#include <diagnostic/placeholder.hpp>
#include <logger/logger.hpp>
#include <query_framework/context/context.hpp>
#include <system_command/system_command.hpp>

LLVM_INCLUDE_BEGIN()
#include <llvm/Object/Archive.h>
#include <llvm/Object/ArchiveWriter.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Path.h>
LLVM_INCLUDE_END()

#include <memory>

namespace compiler::archiver {
	namespace {
		/**
		 * @brief Report an archiving error through the global logger, or print it when there is
		 * no logger (or when called from inside a query).
		 */
		void reportArchivingError(const std::string& message, const std::string& hint) {
			if ((not query::Context::areWeInsideQuery()) and global_state::hasGlobalLogger()) {
				global_state::getGlobalLogger()->log(
					makeBox<dia::PlaceholderError>(base::strConcat(message), base::strConcat(hint))
				);
			} else {
				CORE_USER_LOG("\nERROR: ", message, " ", hint, "\n");
			}
		}

		/**
		 * @brief Archive `inputs` with an external `<archiver> rcs` command.
		 */
		base::OkBad archiveWithExternalTool(
			const artifacts::FileArtifact&              output,
			const std::vector<artifacts::FileArtifact>& inputs,
			const std::string&                          archiver_path
		) {
			// `ar rcs <archive> <objs...>` — standard POSIX archive tool invocation.
			// r: insert with replace, c: silently create missing archive, s: write symbol index.
			system_command::SystemCommand command(archiver_path);
			command.addArg("rcs");
			command.addArg(output.file.getFilePath().native());

#if BASE_TARGET_OS_MACOS
			// Apple's cctools `ar` stamps each member with its mtime and the current uid/gid, so
			// re-archiving the same objects yields different bytes and every consumer of the
			// archive hash sees a spurious change. It has no deterministic flag (`-D` is
			// rejected); the cctools mechanism is this environment variable, which zeroes all
			// three.
			command.addEnv("ZERO_AR_DATE", "1");
#endif

			for (const auto& object_file_path: inputs)
				command.addArg(object_file_path.file.getFilePath().native());

			auto exit_code = command.execute(system_command::SystemCommand::ExitCodeHandling::Warn);
			if (exit_code == 0) return base::OK;

			reportArchivingError(
				"Archiving of the static library failed. See the archiver output above.",
				"Check that the selected archiver is installed and accessible via PATH."
			);
			return base::BAD;
		}

		/**
		 * @brief Write `inputs` and every member of `bundled_archives` into `output` with LLVM's
		 * archive writer. The archive is deterministic (zeroed timestamps and ids) and has a
		 * symbol table. Members of the bundled archives are copied as they are, so duplicate
		 * member names are kept.
		 */
		base::OkBad archiveInProcess(
			const artifacts::FileArtifact&              output,
			const std::vector<artifacts::FileArtifact>& inputs,
			const std::vector<std::string>&             bundled_archives
		) {
			constexpr bool DETERMINISTIC = true;

			std::vector<llvm::NewArchiveMember> members;
			// Members taken from a bundled archive point into that archive's buffer, so the
			// buffers must outlive `writeArchive`.
			std::vector<std::unique_ptr<llvm::MemoryBuffer>> bundled_buffers;

			for (const auto& input: inputs) {
				const auto& input_path = input.file.getFilePath().native();
				auto        member     = llvm::NewArchiveMember::getFile(input_path, DETERMINISTIC);
				if (!member) {
					reportArchivingError(
						base::strConcat("Could not read object file '", input_path, "'."),
						llvm::toString(member.takeError())
					);
					return base::BAD;
				}
				// Store the file name only, like `ar` does; the name points into the member's own
				// buffer identifier, so it stays valid.
				member->MemberName = llvm::sys::path::filename(member->MemberName);
				members.push_back(std::move(*member));
			}

			for (const auto& archive_path: bundled_archives) {
				auto buffer = llvm::MemoryBuffer::getFile(archive_path);
				if (!buffer) {
					reportArchivingError(
						base::strConcat("Could not read the static library '", archive_path, "'."),
						buffer.getError().message()
					);
					return base::BAD;
				}

				auto archive = llvm::object::Archive::create((*buffer)->getMemBufferRef());
				if (!archive) {
					reportArchivingError(
						base::strConcat("'", archive_path, "' is not a valid static library."),
						llvm::toString(archive.takeError())
					);
					return base::BAD;
				}

				llvm::Error children_error = llvm::Error::success();
				for (const auto& child: (*archive)->children(children_error)) {
					auto member = llvm::NewArchiveMember::getOldMember(child, DETERMINISTIC);
					if (!member) {
						reportArchivingError(
							base::strConcat("Could not read a member of '", archive_path, "'."),
							llvm::toString(member.takeError())
						);
						llvm::consumeError(std::move(children_error));
						return base::BAD;
					}
					members.push_back(std::move(*member));
				}
				if (children_error) {
					reportArchivingError(
						base::strConcat("Could not read the members of '", archive_path, "'."),
						llvm::toString(std::move(children_error))
					);
					return base::BAD;
				}

				bundled_buffers.push_back(std::move(*buffer));
			}

			auto write_error = llvm::writeArchive(
				output.file.getFilePath().native(),
				members,
				llvm::SymtabWritingMode::NormalSymtab,
				llvm::object::Archive::getDefaultKind(),
				DETERMINISTIC,
				/*Thin=*/false
			);
			if (write_error) {
				auto reason = llvm::toString(std::move(write_error));
				reportArchivingError("Archiving of the static library failed.", reason);
				return base::BAD;
			}

			return base::OK;
		}
	}

	base::OkBad createArchive(
		const artifacts::FileArtifact&              output,
		const std::vector<artifacts::FileArtifact>& inputs,
		const ArchivingOptions&                     options
	) {
		time_stats::TrackCategoryTime linking_time(time_stats::TimeCategories::Linking);

		if (options.archiver_path.has_value() and not options.bundled_archives.empty()) {
			reportArchivingError(
				"An external archiver cannot bundle other static libraries.",
				"Remove the archiver option to bundle static libraries into the archive."
			);
			return base::BAD;
		}

		// Artifact Manager can pre-create an empty file for this artifact path.
		// Also remove any existing .a so the archive is built fresh from the current objects,
		// instead of updating/reusing members from a previous archive.
		if (output.file.exists()) {
			auto deleted = fs::FileManager::deleteFile(output.file);
			if (!deleted && output.file.exists()) {
				reportArchivingError(
					"Archiving of the static library failed.",
					"Could not remove existing output file before invoking the archiver. "
					"Check filesystem permissions for the artifacts directory."
				);
				return base::BAD;
			}
		}

		CORE_USER_LOG("Archiving static library: ", output.file.getFilePath().name(), "\n");

		if_opt_some(options.archiver_path, archiver_path) {
			return archiveWithExternalTool(output, inputs, archiver_path);
		}
		return archiveInProcess(output, inputs, options.bundled_archives);
	}
}
