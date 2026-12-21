// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "debug_info.hpp"

#include <debug_info/debug_info_io.hpp>
#include <driver/operations/generic_operations.hpp>
#include <frontend/module_tree/module_tree.hpp>
#include <frontend/pst_parser/base_element/lang_parser_element.hpp>
#include <global_state/artifacts_location.hpp>

#include <filesystem/file.hpp>
#include <hashing/hash.hpp>
#include <logger/file_failures.hpp>
#include <logger/logger.hpp>
#include <query_framework/input_query/query_input.hpp>
#include <query_framework/input_query/query_input_impl.hpp>
#include <query_framework/standard_query/query_artifacts_macros.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <token_source/source.hpp>

#include <fstream>
#include <sstream>

namespace compiler::driver {
	constexpr std::string_view DEBUG_INFO_FINAL_EXTENSION = ".di";

	debug_info::FilePosition resolveDebugInfoPosition(
		query::Context& ctx, const debug_info::PstHashPostion& pos
	) {
		auto source_position = pst::LangElement::getByStableHash(pos.postion_scope_begin)
		                           .unlock(ctx)
		                           ->getSourcePosition()
		                           .unlock(ctx);

		if_opt_some(pos.postion_scope_end, end_hash) {
			auto end_position = pst::LangElement::getByStableHash(end_hash)
			                        .unlock(ctx)
			                        ->getSourcePosition()
			                        .unlock(ctx);
			source_position   = dia::SourcePosition::merge(source_position, end_position);
		}

		auto [start_line, start_column] = source_position.getStartLineColumn();
		auto [end_line, end_column]     = source_position.getEndLineColumn();

		return debug_info::FilePosition{
			.file_path    = source_position.getSource()->getFile().getFilePath().string(),
			.start_line   = start_line,
			.start_column = start_column,
			.end_line     = end_line,
			.end_column   = end_column,
		};
	}

	base::Bit256 KeyOf_DebugInfoForModule::queryStablePerfectHash() const {
		auto component_hash = compiler::frontend::ModuleTree::getPathComponentHash(module_id);
		hashing::addToHash(component_hash.partial, std::to_underlying(backend_type));
		return component_hash.partial.finalize();
	}

	struct IMPLEMENT_QUERY(DebugInfoForModule, query::QResult<artifacts::FileArtifact>) {
		QUERY_ARTIFACTS_MACROS
		QUERY_AUTO_CACHE_COPY

		/**
		 * @brief The on-disk artifact name a DebugInfoForModule produces for a given stable hash.
		 */
		static std::string artifactName(query::QueryStableHash hash) {
			return hash.toStringHex() + std::string(DEBUG_INFO_FINAL_EXTENSION);
		}

		static std::string outputArtifactName(const QKey& key) {
			return artifactName(key.queryStablePerfectHash());
		}

		static auto provide([[maybe_unused]] query::Context& ctx, const QKey& key) -> PResult {
			UNPACK_QRESULT_CREF(
				auto compile_module_result =,
				ctx.query<CompileModule>(
					{ key.module_id, key.backend_type, /*build_debug_info=*/true }
				)
			);
			CORE_ASSERT(
				compile_module_result.debug_info.has_value(),
				"CompileModule does not return debug info. This should never happen."
			);

			//  @TODO: #2323 this is an expensive copy, this issue would fix this.
			auto debug_info = compile_module_result.debug_info.value();
			debug_info.resolvePositions(
				[&](const debug_info::PstHashPostion& pos) -> debug_info::FilePosition {
					return resolveDebugInfoPosition(ctx, pos);
				}
			);

			auto output_or_error
			    = getQueryFileArtifact(base::StrID(outputArtifactName(key).c_str()));
			if (!output_or_error.has_value()) {
				logger::reportFileFailure(
					logger::FileFailure::Error, "prepare a debug-info file", output_or_error.error()
				);
				return query::Failed();
			}
			auto output = std::move(output_or_error).value();

			std::ostringstream serialized;
			debug_info::saveToStream(debug_info, serialized);
			auto written = output.write(serialized.view());
			if (!written.has_value()) {
				logger::reportFileFailure(
					logger::FileFailure::Error, "write a debug-info file", written.error()
				);
				return query::Failed();
			}
			return output;
		}

		static auto loadFromDisk(const QKey& key) -> base::Optional<PResult> {
			auto artifact_name = outputArtifactName(key);
			auto collection    = getQueryArtifactsCollection();
			if (!collection.has_value()) return {};

			// Also marks the file as used, so the unused-artifact cleanup keeps it.
			auto output_maybe
			    = collection.value()->fileArtifactAtMaybe(base::StrID(artifact_name.c_str()));
			if (!output_maybe.has_value()) return {};

			return output_maybe.value();
		}

		/**
		 * Deletes the on-disk debug-info artifact identified by its stable key hash.
		 */
		static auto deleteFromDisk(query::QueryStableHash hash) -> bool {
			auto collection = getQueryArtifactsCollection();
			if (!collection.has_value()) return false;
			return collection.value()->deleteFileArtifact(base::StrID(artifactName(hash).c_str()));
		}
	};

	QUERY_IMPLEMENTATION_BOILERPLATE(DebugInfoForModule);
}
