// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <driver/diagnostics/log_helpers.hpp>
#include <driver/incremental_utils/collect_input.hpp>
#include <driver/initialize.hpp>
#include <driver/standard_library/standard_library.hpp>
#include <frontend/module_tree/functors.hpp>
#include <frontend/module_tree/module_flags/module_flags.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/module_tree/module_tree_builder.hpp>
#include <frontend/module_tree/module_tree_modifier.hpp>
#include <frontend/module_tree/queries.hpp>
#include <frontend/module_tree/source_file.hpp>
#include <frontend/module_tree/standard_module_tree.hpp>
#include <frontend/packages/packages.hpp>
#include <frontend/pst_parser/access/source_position_locked.hpp>
#include <frontend/pst_parser/base_element/lang_parser_element.hpp>
#include <global_state/packages.hpp>
#include <helios/queries/queries.hpp>
#include <lsp_interface/compiler.hpp>
#include <lsp_interface/diagnostics.hpp>
#include <lsp_interface/hover.hpp>
#include <lsp_interface/inlay_hints.hpp>
#include <lsp_interface/positions.hpp>
#include <lsp_interface/semantic_tokens.hpp>
#include <mir/mir_lowering/mir_unit.hpp>

#include <diagnostic/core/common_classes.hpp>
#include <diagnostic/core/diagnostic_arguments_forward.hpp>
#include <diagnostic/message.hpp>
#include <diagnostic/stable_position.hpp>
#include <query_framework/context/context_fd.hpp>
#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/entry/with_context_do.hpp>
#include <query_framework/external/api.hpp>
#include <query_framework/module_flags/module_flags.hpp>

#include <algorithm>
#include <cctype>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>

namespace duck_ls {

	using namespace compiler;
	using namespace compiler::frontend;

	namespace {
		bool hasDirectoryMainModuleFile(const fs::FilePath& dir_path) {
			if (!dir_path.exists()) return false;
			return dir_path.join(dir_path.name() + std::string(LANG_MODULE_FILE)).exists();
		}

		void collectInputsFor(const fs::File& file, std::vector<query::external::InputData>& out) {
			for (auto& source_file: SourceFile::getSourceFilesFromPath(file.getFilePath()))
				compiler::driver::collectQueryInputsFromPst(source_file->getPST(), out);
		}

		base::Optional<base::Ref<ModuleTree>> findModuleForFile(const fs::File& file) {
			auto source_files = SourceFile::getSourceFilesFromPath(file.getFilePath());
			if (source_files.empty()) return {};

			auto module_id = source_files.back()->getModule().illegalAccess().getID();
			return GetModuleID_Functor::getModRefUseOnlyWhenYouKnowWhatYouAreDoingThisCanModifyInput(
				module_id
			);
		}

		base::CRef<ModuleTree> getRootModule(ModuleID module_id) {
			base::CRef<ModuleTree> module = getModuleRef(module_id);
			while (auto parent = module->getParentModule())
				module = getModuleRef(parent.value().illegalAccess().getID());
			return module;
		}

		base::Optional<base::CRef<ModuleTree>> findLoadedPackageOf(const fs::FilePath& path) {
			auto source_files = SourceFile::getSourceFilesFromPath(path);
			if (source_files.empty()) return {};

			return getRootModule(source_files.back()->getModule().illegalAccess().getID());
		}

		dia::CodeLocation updatePositionWithHashCodeLocation(
			dia::HashCodeLocation hash_code_location
		) {
			dia::StablePosition stable_position(
				pst::LangElement::getActiveSourcePosition,
				pst::LangElement::getActiveSourcePositionIllegalAccess,
				hash_code_location.begin_node,
				hash_code_location.end_node
			);
			auto updated_source_pos = stable_position.getActiveSourcePositionIllegalAccess();
			auto updated_code_location
			    = dia::CodeLocationArgument::FileLocation::fromSourcePosition(updated_source_pos);
			return updated_code_location.toCodeLocation();
		}

		void collectErrorsFromModuleTree(
			base::CRef<ModuleTree> module, std::vector<CRef<dia::dia_args::Diagnostic>>& out
		) {
			auto main_file
			    = GetFileID_Functor::getFileRefUseOnlyWhenYouKnowWhatYouAreDoingThisCanModifyInput(
					module->getMainSourceFile().illegalAccess().getID()
				);
			main_file->getPST()->getLogger()->collectDiagnostics(out);

			for (const auto& submodule_id_locked:
			     module->as<StandardModuleTreeNode>()->getSubmodules().illegalAccess())
				collectErrorsFromModuleTree(
					getModuleRef(submodule_id_locked.illegalAccess().getID()), out
				);
		}

		bool isModuleTreeParsedSuccessfully(base::CRef<ModuleTree> module) {
			auto main_file
			    = GetFileID_Functor::getFileRefUseOnlyWhenYouKnowWhatYouAreDoingThisCanModifyInput(
					module->getMainSourceFile().illegalAccess().getID()
				);

			if (main_file->getPST()->getLogger()->hasErrors()) return false;

			bool all_submodules_parsed_successfully = true;
			for (const auto& submodule_id_locked:
			     module->as<StandardModuleTreeNode>()->getSubmodules().illegalAccess())
				all_submodules_parsed_successfully &= isModuleTreeParsedSuccessfully(
					getModuleRef(submodule_id_locked.illegalAccess().getID())
				);
			return all_submodules_parsed_successfully;
		}
	}

	/**
	 * @brief Create a package ID from the path of the package root.
	 *
	 * @param package_root
	 * @return base::StrID
	 */
	base::StrID packageIdForRoot(const fs::FilePath& package_root) {
		std::string name;
		for (const char c: package_root.name())
			name += std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_';

		std::ostringstream id;
		id << name << '_' << std::hex << std::setw(16) << std::setfill('0')
		   << std::hash<std::string>{}(package_root.absolute().genericString());

		return packages::sanitizePackageID(id.str());
	}

	Compiler::Compiler(
		base::Ref<ServerSession>                                                session,
		base::Ref<FilesCache>                                                   files,
		compiler::driver::CompilerModeOfOperationAndOptions::LanguageServerMode options
	):
		  session(session),
		  files(files),
		  options(std::move(options)),
		  report(compiler::driver::diagnostics::makeGlobalLoggerReporter()) {}

	base::OkBad Compiler::initialize() {
		query::setTrackReverseGraph(true);
		compiler::frontend::use_module_modifier_remove = true;

		if_opt_some(compiler::driver::resolveStdPath(options.stdlib_options), std_path) {
			raw_package_infos
			    = compiler::driver::getStandardLibraryPackages(std_path, report).copyValueOr({});
		}

		return compiler::driver::initializeTheCompiler(options).status();
	}

	void Compiler::addWorkspace(const lsp::Uri& root) {
		if_opt_some(files->sourcePathFor(root), path) files->addWorkspaceRoot(path);
	}

	base::Optional<fs::FilePath> Compiler::walkToPackageRoot(const fs::FilePath& path) {
		auto workspace_root = files->workspaceRootFor(path);
		if (workspace_root.empty()) return {};

		base::Optional<fs::FilePath> package_root;

		for (auto current = path.parentPath();; current = current.parentPath()) {
			if (!hasDirectoryMainModuleFile(current)) break;
			package_root = current;
			if (current == workspace_root.value()) break;
			// The filesystem root is its own parent, so it has to end the walk explicitly.
			if (current == current.parentPath()) break;
		}

		return package_root;
	}

	void Compiler::loadPackage(
		const fs::FilePath& package_root, const packages::RawPackageInfo& raw_package_info
	) {
		auto module_id = StandardModuleTreeBuilder::create(
							 fs::File(package_root), raw_package_info.package_id, getResolver()
		)
		                     ->getModuleID();

		auto package_info
		    = packages::createPackageInfo(raw_package_info, raw_package_infos, report, module_id);
		CORE_ASSERT(package_info.has_value(), "should always be valid");
		global_state::setters::addPackage(*package_info);
		tracked_packages.push_back(module_id);
		raw_package_infos.push_back(raw_package_info);

		std::cerr << "duck_ls: loaded package " << package_root.strView() << "\n";
	}

	void Compiler::reloadPackageOwning(const fs::FilePath& path) {
		// @TODO: #3607 fix when main package file is deleted or added
		auto package_root = walkToPackageRoot(path);
		if (package_root.empty()) return;

		// Tear the package down and walk it again: rebuilding is affordable for watcher events,
		// and incremental structural edits are where the subtle bugs live.
		auto root_module_file
		    = package_root.value().join(package_root.value().name() + std::string(LANG_MODULE_FILE));
		auto root_file = files->isOpened(root_module_file)
		                   ? fs::File(files->cachePath(root_module_file))
		                   : fs::File(root_module_file);

		base::Optional<packages::RawPackageInfo> rpi;

		if (auto module_ref_opt = findModuleForFile(root_file)) {
			// If the module is found, meaning the package is loaded, we want to reuse the
			// RawPackageInfo. It holds the dependencies of the package.
			auto module_ref     = *module_ref_opt;
			auto package_id     = module_ref->getPackage().illegalAccess().getID();
			auto raw_package_it = getRawPackageWithID(package_id);
			rpi                 = *raw_package_it;

			global_state::setters::removePackage(module_ref->getModuleID());
			std::erase(tracked_packages, module_ref->getModuleID());
			raw_package_infos.erase(raw_package_it);

			StandardModuleTreeModifier::removeModuleRecursive(module_ref);
		} else {
			auto package_id = packageIdForRoot(*package_root);

			rpi = packages::RawPackageInfo{
				.package_id   = package_id,
				.package_name = package_id,
				.version      = base::StrID("not_supported"),
				.package_path = *package_root,
				.features     = {},
				.dependencies = {},
			};

			if (stdActive()) {
				auto result
				    = compiler::driver::addDependenciesOnStandardLibraryForPackage(*rpi, report);
				CORE_ASSERT(result.isOk(), "Should always be valid.");
			}
		}

		loadPackage(package_root.value(), *rpi);

		auto new_inputs = compiler::driver::collectInputDataFromGlobalPackagesFromCurrentMetadata();
		query::external::invalidateQueries(std::move(new_inputs), {}, {});
	}

	void Compiler::swapMainSourceFile(
		base::Ref<ModuleTree> module, const fs::File& current, const fs::File& replacement
	) {
		// The old PST must still exist while its inputs are collected.
		std::vector<query::external::InputData> previous_inputs;
		previous_inputs.push_back(pst::SourcePositionLocked::getQueryInputNode());
		for (auto& source_file: SourceFile::getSourceFilesFromPath(current.getFilePath()))
			previous_inputs.emplace_back(
				QueryFileSideInput::getID(), source_file->getComponentHash().hash
			);
		collectInputsFor(current, previous_inputs);

		StandardModuleTreeModifier::removeMainSourceFile(module);
		StandardModuleTreeModifier::setMainSourceFile(module, replacement);

		std::vector<query::external::InputData> new_inputs;
		collectInputsFor(replacement, new_inputs);

		query::external::invalidateQueries(std::move(new_inputs), { previous_inputs }, {});
	}

	void Compiler::openDocument(
		const lsp::Uri& uri, std::string_view language_id, i32 version, std::string_view text
	) {
		// A freshly opened editor holds no tokens yet, whatever it held for this URI before.
		analysed_tokens_sent.erase(uri);

		auto cache_path = files->openDocument(uri, language_id, version, text);
		if (cache_path.empty()) {
			std::cerr << "duck_ls: unsupported document URI: " << uri.toString() << "\n";
			return;
		}

		auto source = files->sourcePath(cache_path.value());

		if (!source.isRegularFile()) {
			std::cerr << "duck_ls: a document with no file behind it is not supported yet: "
			          << uri.toString() << "\n";
			return;
		}

		auto source_file    = fs::File(source);
		auto module_ref_opt = findModuleForFile(source_file);

		if_opt_some(module_ref_opt, module_ref) {
			swapMainSourceFile(module_ref, source_file, fs::File(cache_path.value()));
			return;
		}
		if_opt_none(module_ref_opt) {
			if (walkToPackageRoot(source).empty()) {
				std::cerr << "duck_ls: no package root for " << source.strView() << "\n";
				return;
			}

			reloadPackageOwning(source);
		}
	}

	base::OkBad Compiler::updateDocument(
		const lsp::Uri&                                        uri,
		i32                                                    version,
		const lsp::Array<lsp::TextDocumentContentChangeEvent>& changes
	) {
		auto cache_path = files->cachePathFor(uri);
		if (cache_path.empty() || !cache_path.value().exists()) {
			std::cerr << "duck_ls: change for a document with no buffer: " << uri.toString()
			          << "\n";
			return base::BAD;
		}

		auto file = fs::File(cache_path.value());

		std::vector<query::external::InputData> previous_inputs;
		previous_inputs.push_back(pst::SourcePositionLocked::getQueryInputNode());
		collectInputsFor(file, previous_inputs);

		if (files->updateDocument(uri, version, changes).isBad()) return base::BAD;

		StandardModuleTreeModifier::fileModified(file);

		std::vector<query::external::InputData> new_inputs;
		collectInputsFor(file, new_inputs);

		query::external::invalidateQueries(std::move(new_inputs), { previous_inputs }, {});
		return base::OK;
	}

	base::OkBad Compiler::closeDocument(const lsp::Uri& uri) {
		analysed_tokens_sent.erase(uri);

		auto cache_path = files->cachePathFor(uri);
		if (cache_path.empty() || !files->isOpened(uri)) return base::BAD;

		auto cache_file = fs::File(cache_path.value());
		auto source     = files->sourcePath(cache_path.value());

		if (!source.isRegularFile()) {
			files->closeDocument(uri);
			reloadPackageOwning(source);
			return base::OK;
		}

		if_opt_some(findModuleForFile(cache_file), module_ref) {
			swapMainSourceFile(module_ref, cache_file, source);
		}

		files->closeDocument(uri);
		return base::OK;
	}

	void Compiler::fileCreatedOrDeletedOnDisk(const lsp::Uri& uri) {
		if_opt_some(files->sourcePathFor(uri), source) reloadPackageOwning(source);
	}

	void Compiler::publishDiagnostics(const base::Optional<lsp::Uri>& queried_uri_opt) {
		base::Optional<fs::FilePath>        queried_file_opt;
		std::vector<base::CRef<ModuleTree>> modules;

		if_opt_some(queried_uri_opt, uri) {
			auto cache_path = files->cachePathFor(uri);
			// Cache path is invalid only if and only if the URI type is not supported.
			if (cache_path.empty()) return;

			queried_file_opt
			    = files->isOpened(uri) ? cache_path.value() : files->sourcePath(cache_path.value());

			if_opt_some(findLoadedPackageOf(queried_file_opt.value()), root_module)
				modules.push_back(root_module);
		}
		if_opt_none(queried_file_opt) {
			for (auto id: tracked_packages) modules.push_back(getModuleRef(id));
		}

		std::unordered_map<lsp::Uri, std::vector<lsp::Diagnostic>> published;

		std::vector<CRef<dia::dia_args::Diagnostic>> collected;
		base::Optional<fs::FilePath>                 main_path_opt;

		for (auto root_module: modules) {
			auto main_source_file
			    = getFileRef(root_module->getMainSourceFile().illegalAccess().getID());
			if_opt_none(main_path_opt) main_path_opt
			    = main_source_file->getFileIllegalAccess().getFilePath();

			collectErrorsFromModuleTree(root_module, collected);

			// Semantic analysis only runs once the whole package parses.
			if (isModuleTreeParsedSuccessfully(root_module))
				query::utils::withContextDo([&](query::Context& ctx) -> void {
					auto hout
					    = ctx.query<helios::QueryModuleHOUTRecursively>(root_module->getModuleID());

					// MIR lowering can produce errors, so it has to run as well.
					if (hout.hasValue())
						for (const auto& item: hout.valueOrPanic()) mir::lowerToMIRUnit(ctx, item);
				});
		}

		if_opt_some(main_path_opt, main_path) {
			query::Context::collectAndUpdateAllDiagnostic(
				collected, updatePositionWithHashCodeLocation
			);

			EvaluationContext ctx(main_path, queried_file_opt.copyValueOr(main_path), files);

			// The queried file always gets an entry, so that fixing its last error clears it.
			published.emplace(ctx.resolve(ctx.queried_file), std::vector<lsp::Diagnostic>{});

			for (const auto& diagnostic: collected) {
				LSPDiagnosticResult result = evaluateToLanguageServerMessage(diagnostic, ctx);
				published[result.uri].push_back(std::move(result.diagnostic));
			}
		}

		// Files that had diagnostics before and have none now must be cleared explicitly.
		for (const auto& [previous_uri, previous]: last_published_diagnostics)
			if (!previous.empty() && !published.contains(previous_uri))
				published.emplace(previous_uri, std::vector<lsp::Diagnostic>{});

		for (const auto& [published_uri, diagnostics]: published)
			session->pushDiagnostics(published_uri, diagnostics);

		last_published_diagnostics = std::move(published);
	}

	SemanticTokensAnswer Compiler::semanticTokens(const lsp::Uri& uri) {
		using Kind = SemanticTokensAnswer::Kind;

		auto cache_path = files->cachePathFor(uri);
		if (cache_path.empty()) return { .kind = Kind::NoDocument };

		auto path
		    = files->isOpened(uri) ? cache_path.value() : files->sourcePath(cache_path.value());

		auto source_files = SourceFile::getSourceFilesFromPath(path);
		if (source_files.empty()) return { .kind = Kind::NoDocument };

		auto root_module = findLoadedPackageOf(path);
		bool analyze     = root_module.has_value() && isModuleTreeParsedSuccessfully(*root_module);

		// While the package does not parse, every name would lose its classification on the
		// first keystroke that breaks the syntax and get it back on the one that fixes it.
		// The client shifts the tokens it holds through the edits on its own, so keeping them
		// is the better answer, once it has some.
		if (!analyze && analysed_tokens_sent.contains(uri)) return { .kind = Kind::KeepPrevious };

		SemanticTokensAnswer answer{ .kind = Kind::Tokens };
		query::utils::withContextDo([&](query::Context& ctx) {
			answer.tokens = collectSemanticTokens(ctx, source_files.back(), analyze);
		});
		if (analyze && files->isOpened(uri)) analysed_tokens_sent.insert(uri);
		return answer;
	}

	base::Optional<base::Ref<SourceFile>> Compiler::openedSourceFile(const lsp::Uri& uri) {
		if (!files->isOpened(uri)) return {};

		auto cache_path = files->cachePathFor(uri);
		if (cache_path.empty()) return {};

		auto source_files = SourceFile::getSourceFilesFromPath(cache_path.value());
		if (source_files.empty()) return {};
		return source_files.back();
	}

	lsp::TextDocumentHoverResult Compiler::hover(const lsp::Uri& uri, const lsp::Position& position) {
		auto source_file_opt = openedSourceFile(uri);
		if (source_file_opt.empty()) return nullptr;
		auto source_file = source_file_opt.value();

		const auto content = source_file->getFileIllegalAccess().getContent();
		auto       offset  = toCodePointOffset(content.view().stringView(), position);
		if (offset.empty()) return nullptr;

		auto hover = hoverAt(source_file, offset.value());
		if (hover.empty()) return nullptr;

		lsp::Hover result{
			.contents = lsp::MarkupContent{
				.kind  = lsp::MarkupKind::Markdown,
				.value = std::move(hover.value().markdown),
			},
		};
		if (hover.value().position.has_value())
			result.range = toLspRange(hover.value().position.value());

		return result;
	}

	lsp::TextDocumentInlayHintResult Compiler::inlayHints(
		const lsp::Uri& uri, const lsp::Range& range
	) {
		auto source_file_opt = openedSourceFile(uri);
		if (source_file_opt.empty()) return nullptr;
		auto source_file = source_file_opt.value();

		const auto content = source_file->getFileIllegalAccess().getContent();
		const auto text    = content.view().stringView();

		auto first = toCodePointOffset(text, range.start);
		if (first.empty()) return nullptr;
		// An end past the last line means the range runs to the end of the file.
		auto last
		    = toCodePointOffset(text, range.end).copyValueOr(std::numeric_limits<usize>::max());

		std::vector<lsp::InlayHint> hints;
		for (auto& hint: inlayHintsIn(source_file, first.value(), last)) {
			std::string_view prefix;
			bool             padding_left = false;
			switch (hint.kind) {
			case Hint::Kind::VariableType:
				prefix = ": ";
				break;
			case Hint::Kind::ReturnType:
				prefix       = "-> ";
				padding_left = true;
				break;
			}
			const auto position = toLspRange(hint.anchor).end;
			auto       label    = base::strConcat(prefix, hint.label);
			// A double click writes the hint into the code, where the padding is a space.
			auto inserted = padding_left ? base::strConcat(" ", label) : label;
			hints.push_back(
				lsp::InlayHint{
					.position    = position,
					.label       = label,
					.kind        = lsp::InlayHintKind::Type,
					.textEdits   = std::vector{ lsp::TextEdit{
						.range   = { .start = position, .end = position },
						.newText = std::move(inserted),
					} },
					.paddingLeft = padding_left,
				}
			);
		}
		return hints;
	}

	bool Compiler::stdActive() const { return options.stdlib_options.stdActive(); }

	compiler::frontend::FileResolver Compiler::getResolver() const {
		return [this](const fs::File& source_file) -> fs::File {
			auto source_path = source_file.getFilePath();
			if (files->isOpened(source_path)) return { files->cachePath(source_path) };
			return source_file;
		};
	}

	std::vector<compiler::frontend::packages::RawPackageInfo>::iterator Compiler::getRawPackageWithID(
		base::StrID package_id
	) {
		auto it = std::ranges::find_if(raw_package_infos, [&](auto& rpi) {
			return rpi.package_id == package_id;
		});
		CORE_ASSERT(it != raw_package_infos.end(), "Should always be found.");
		return it;
	}
}
