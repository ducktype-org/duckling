// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <driver/options.hpp>
#include <frontend/module_tree/module_id.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/module_tree/source_file.hpp>
#include <frontend/packages/packages.hpp>
#include <lsp/types.h>
#include <lsp/uri.h>
#include <lsp_interface/files_cache.hpp>
#include <lsp_interface/server_session.hpp>

#include <base/collections/optional.hpp>
#include <base/pointers/ref.hpp>
#include <base/types/ok_bad.hpp>

#include <filesystem/file.hpp>
#include <filesystem/file_path.hpp>
#include <string_id/string_id.hpp>

#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class LspCompilerTest;

namespace duck_ls {

	/**
	 * @brief Derives a package ID that stays the same across reloads of the same directory.
	 *
	 * The package ID is the root of every component hash, so a random one would make every
	 * reload a full recompile.
	 */
	base::StrID packageIdForRoot(const fs::FilePath& package_root);

	/**
	 * @brief The answer to a semantic tokens request.
	 */
	struct SemanticTokensAnswer final {
		enum class Kind {
			/// `tokens` holds the answer.
			Tokens,
			/// The document is not part of any loaded package: there is nothing to send.
			NoDocument,
			/// The package does not parse, and the client already holds tokens from an earlier
			/// analysis of this document. Those are better than anything that can be computed
			/// now, so the client should keep them.
			KeepPrevious,
		};

		Kind                kind = Kind::NoDocument;
		lsp::SemanticTokens tokens{};
	};

	/**
	 * @brief Everything the protocol handlers ask of the compiler: it keeps the module tree in
	 * step with what the editor holds open, and answers with the diagnostics of the resulting
	 * compilation.
	 */
	class Compiler {
	public:
		Compiler(
			base::Ref<ServerSession>                                                session,
			base::Ref<FilesCache>                                                   files,
			compiler::driver::CompilerModeOfOperationAndOptions::LanguageServerMode options = {}
		);

		Compiler(const Compiler&)            = delete;
		Compiler& operator=(const Compiler&) = delete;
		virtual ~Compiler()                  = default;

		/**
		 * @brief Initializes the compiler driver with the options given at construction and
		 * registers the standard library packages.
		 *
		 * @pre Called once per process, before any document is handled, with the global logger
		 * already set.
		 * @return Bad when the initialization failed; the reason is reported to the global logger.
		 */
		base::OkBad initialize();

		/**
		 * @brief Registers a workspace root, bounding the upward search for a package root.
		 */
		virtual void addWorkspace(const lsp::Uri& root);

		/**
		 * @brief Makes the document resolve to the editor's buffer instead of its own content.
		 */
		virtual void openDocument(
			const lsp::Uri& uri, std::string_view language_id, i32 version, std::string_view text
		);

		/**
		 * @brief Applies the client's changes to the buffer and reparses what depended on it.
		 *
		 * @return Bad when the document was not open, so nothing was recompiled.
		 */
		virtual base::OkBad updateDocument(
			const lsp::Uri&                                        uri,
			i32                                                    version,
			const lsp::Array<lsp::TextDocumentContentChangeEvent>& changes
		);

		/**
		 * @brief Makes the document resolve to the file behind it again.
		 *
		 * @return Bad when the document was not open, so nothing was swapped back.
		 */
		virtual base::OkBad closeDocument(const lsp::Uri& uri);

		/**
		 * @brief Reacts to a file appearing or disappearing outside the editor.
		 */
		virtual void fileCreatedOrDeletedOnDisk(const lsp::Uri& uri);

		/**
		 * @brief Compiles the package the document belongs to and pushes its diagnostics.
		 *
		 * The URI only says which package to compile: the diagnostics come from all of it, not
		 * just from that one document.
		 */
		virtual void publishDiagnostics(const base::Optional<lsp::Uri>& queried_file_opt);

		/**
		 * @brief Classifies the tokens of the document for highlighting.
		 *
		 * Names are classified semantically only when the package the document belongs to
		 * parses. When it does not, the tokens of the last analysis are kept if the client was
		 * sent any since the document was opened; otherwise an empty token list is returned as
		 * a fallback.
		 */
		virtual SemanticTokensAnswer semanticTokens(const lsp::Uri& uri);
		
		/**
		 * @brief The hover for `position` in the document at `uri`: the type of what is under it.
		 *
		 * Reads the editor's buffer when the document is open and the file on disk otherwise.
		 *
		 * @return Null when there is nothing to show, including for a URI the server cannot name a
		 * file with and for a file that belongs to no loaded package.
		 * Also returns Null when the file is not open.
		 */
		virtual lsp::TextDocumentHoverResult hover(
			const lsp::Uri& uri, const lsp::Position& position
		);

		/**
		 * @brief The inlay hints for `range` of the document at `uri`.
		 * For now only the types of the variables
		 * declared there without one, like `: i64` after the `x` of `var x = 3i64;`.
		 *
		 * @return Null when the document is not open, belongs to no loaded package,
		 * or range starts past its last line. Otherwise the hints, which may be empty.
		 */
		virtual lsp::TextDocumentInlayHintResult inlayHints(
			const lsp::Uri& uri, const lsp::Range& range
		);

	private:
		/**
		 * @brief The source file of the open document at `uri`, as the compiler parsed it.
		 *
		 * @return Empty when the document is not open or belongs to no loaded package.
		 */
		base::Optional<base::Ref<compiler::frontend::SourceFile>> openedSourceFile(
			const lsp::Uri& uri
		);

		friend class ::LspCompilerTest;

		/**
		 * @brief Finds the package root owning `path`, bounded by the workspace root.
		 */
		base::Optional<fs::FilePath> walkToPackageRoot(const fs::FilePath& path);

		/**
		 * @brief Walks `package_root` into the module tree and registers it as a package.
		 */
		void loadPackage(
			const fs::FilePath&                                 package_root,
			const compiler::frontend::packages::RawPackageInfo& raw_package_info
		);

		/**
		 * @brief Tears the package owning `path` down and walks it again from its source.
		 */
		void reloadPackageOwning(const fs::FilePath& path);

		/**
		 * @brief Swaps the file backing `module` from `current` to `replacement`, invalidating
		 * only the queries that depended on the old one.
		 *
		 * @pre `module` is the module whose main source file is `current`, which is what
		 * `findModuleForFile(current)` answers; the caller resolves it and decides what to do
		 * when the file is not registered at all.
		 */
		void swapMainSourceFile(
			base::Ref<compiler::frontend::ModuleTree> module,
			const fs::File&                           current,
			const fs::File&                           replacement
		);

		bool stdActive() const;

		compiler::frontend::FileResolver getResolver() const;

		std::vector<compiler::frontend::packages::RawPackageInfo>::iterator getRawPackageWithID(
			base::StrID package_id
		);

		base::Ref<ServerSession> session;
		base::Ref<FilesCache>    files;

		compiler::driver::CompilerModeOfOperationAndOptions::LanguageServerMode options;
		compiler::frontend::packages::DiagnosticReporter                        report;

		/// Raw package infos of all of the packages loaded.
		std::vector<compiler::frontend::packages::RawPackageInfo> raw_package_infos{};

		std::vector<compiler::frontend::ModuleID> tracked_packages{};

		/// The last diagnostics pushed per URI, so that stale ones can be cleared.
		std::unordered_map<lsp::Uri, std::vector<lsp::Diagnostic>> last_published_diagnostics{};

		/// Open documents the client has received analysed semantic tokens for since they were
		/// opened, so it has something worth keeping while their package does not parse.
		std::unordered_set<lsp::Uri> analysed_tokens_sent{};
	};
}
