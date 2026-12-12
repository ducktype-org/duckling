// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "dbc_linking.hpp"

#include <debug_info/debug_info_io.hpp>
#include <global_state/artifacts_location.hpp>
#include <global_state/global_logger.hpp>
#include <global_state/packages.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>
#include <base/extend_cpp/vector_utils.hpp>

#include <artifacts/artifacts.hpp>
#include <filesystem/file.hpp>
#include <logger/logger.hpp>
#include <string_id/string_id.hpp>

#include <vm/api/data/function_source_info.hpp>
#include <vm/bytecode/serializer/serializer.hpp>
#include <vm/loader/loader.hpp>

#include <filesystem>
#include <fstream>
#include <ranges>
#include <string_view>
#include <utility>

namespace compiler::driver {

	void deduplicateCodeCollection(vm::code::CodeCollection& code) {
		base::deduplicateBy(code.functions, [](const vm::code::Function& func) {
			return func.name.str.strView();
		});
		base::deduplicateBy(code.external_c_functions, [](const vm::code::ExternalCFunction& func) {
			return func.name.str.strView();
		});
		base::deduplicateBy(code.global_data, [](const vm::code::GlobalData& g) {
			return g.name.str.strView();
		});
		base::deduplicateBy(code.types, [](const vm::code::TypeOfData& f) {
			return vm::code::typeName(f);
		});
		base::deduplicateBy(code.ffi_functions, [](const vm::code::FFIFunction& func) {
			return func.name.str.strView();
		});
		base::deduplicateBy(code.object_files, [](const std::string& file) { return file; });
	}

	base::OkBad linkDVMPackage(
		const std::vector<artifacts::FileArtifact>& objects,
		const std::vector<artifacts::FileArtifact>& debug_info_artifacts,
		const DVMLinkingOptions&                    dvm_linking_options,
		artifacts::FileArtifact&                    output_file
	) {
		vm::loader::Loader dvm_linker;

		std::vector<fs::File> object_files;
		for (const auto& object: objects) {
			auto file = fs::File::open(object.path);
			if (!file.has_value()) {
				CORE_USER_LOG(
					"DVM linking failed: cannot open the module bytecode ", file.error(), "\n"
				);
				return base::BAD;
			}
			object_files.push_back(std::move(file).value());
		}
		for (const auto& link_library: dvm_linking_options.link_libraries) {
			if (!link_library.isRegularFile()) {
				CORE_USER_LOG(
					"DVM linking failed: library to link `",
					link_library.string(),
					"` does not exist.\n"
				);
				return base::BAD;
			}
			object_files.emplace_back(link_library);
		}

		auto parse_result = dvm_linker.parseCodeCollectionFromFiles(object_files);

		if (!parse_result.has_value()) {
			CORE_USER_LOG(
				"DVM linking failed: could not parse compiler-generated module bytecode file.\n"
				"Reason: ",
				parse_result.error(),
				"\n"
			);
			return base::BAD;
		}
		vm::code::CodeCollection merged_code = std::move(parse_result.value());

		// This is also a bit hacky here, because we don't have any other place to put this code.
		base::appendToVector(merged_code.object_files, dvm_linking_options.shared_libraries);

		// @TODO: #2895 deal with this once weak/strong symbols are added
		deduplicateCodeCollection(merged_code);


		// Written atomically, so that another build sharing the folder never reads a half-written
		// package.
		auto written = fs::FileManager::writeFileAtomically(
			output_file.path, [&](std::ostream& out) { vm::code::serializeCode(merged_code, out); }
		);
		if (!written.has_value()) {
			CORE_USER_LOG(
				"DVM linking failed: could not write the package: ", written.error(), "\n"
			);
			return base::BAD;
		}

		std::vector<fs::FilePath> debug_info_paths;
		debug_info_paths.reserve(debug_info_artifacts.size());
		for (auto& art: debug_info_artifacts) debug_info_paths.push_back(art.path);
		for (const auto& link_library: dvm_linking_options.link_libraries)
			if_opt_some(
				vm::api::findDebugInfoNextToBytecode(link_library.string()), debug_info_path
			) {
				debug_info_paths.push_back(debug_info_path);
			}

		if (!debug_info_paths.empty()) {
			base::Optional<debug_info::DebugInfo> merged_debug_info;

			for (const auto& debug_info_path: debug_info_paths) {
				std::ifstream in(debug_info_path.getPath(), std::ios::binary);
				if (!in.is_open()) {
					CORE_USER_LOG("DVM: failed to open debug info artifact for merging\n");
					return base::BAD;
				}
				auto di_or_error = debug_info::loadFromStream(in);
				if (!di_or_error.has_value()) {
					CORE_USER_LOG(
						"DVM: failed to parse debug info file: ",
						debug_info_path.string(),
						"\n"
						"Reason: ",
						di_or_error.error(),
						"\n"
					);
					return base::BAD;
				}
				if (!merged_debug_info.has_value())
					merged_debug_info.emplace(std::move(di_or_error.value()));
				else
					merged_debug_info->mergeFrom(std::move(di_or_error.value()));
			}

			if (merged_debug_info.has_value()) {
				merged_debug_info->module_path = output_file.path.string();

				// Keep the directory part of the artifact name: the output may be an absolute path
				// outside the artifact collection, and the VM looks for the debug info next to it.
				auto di_name
					= std::filesystem::path(output_file.name.str()).replace_extension(".di");
				auto di_output
					= output_file.parent->fileArtifactAtOrNew(base::StrID(di_name.string().c_str()));
				auto di_written
					= fs::FileManager::writeFileAtomically(di_output.path, [&](std::ostream& out) {
						  debug_info::saveToStream(*merged_debug_info, out);
					  });
				if (!di_written.has_value()) {
					CORE_USER_LOG(
						"DVM linking failed: could not write the package debug info: ",
						di_written.error(),
						"\n"
					);
					return base::BAD;
				}
			}
		}

		return base::OK;
	}
}
