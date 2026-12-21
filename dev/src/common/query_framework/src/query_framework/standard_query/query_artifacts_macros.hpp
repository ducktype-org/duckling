// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * Note that this file does not include some dependencies
 * to avoid heavy dependencies on the query framework (i.e. entire compiler).
 * User of the macros should include necessary headers.
 */

#pragma once

/**
 * Adds static functions to a Query Implementation Struct for its artifacts, which live in the
 * collection `query/query<ID>` of the root collection:
 *  - `getQueryArtifactsCollection()` returns that collection, made if needed;
 *  - `getQueryFileArtifact(name)` returns a file artifact in it, made if needed.
 * Both return a message instead if what is needed cannot be made (see
 * `artifacts::ArtifactCollection::subCollectionAtOrNew`).
 */
#define QUERY_ARTIFACTS_MACROS                                                                \
	static std::expected<Ref<artifacts::ArtifactCollection>, std::string>                     \
		getQueryArtifactsCollection() {                                                       \
		return global_state::getRootCollection()                                              \
		    ->subCollectionAtOrNew(base::StrID("query"))                                      \
		    .and_then([](Ref<artifacts::ArtifactCollection> queries) {                        \
				return queries->subCollectionAtOrNew(                                         \
					base::StrID(base::strConcat("query", QueryType::getID().asInt()).c_str()) \
				);                                                                            \
			});                                                                               \
	}                                                                                         \
                                                                                              \
	static std::expected<artifacts::FileArtifact, std::string> getQueryFileArtifact(          \
		base::StrID artifact_name                                                             \
	) {                                                                                       \
		return getQueryArtifactsCollection().and_then(                                        \
			[&](Ref<artifacts::ArtifactCollection> collection) {                              \
				return collection->fileArtifactAtOrNew(artifact_name);                        \
			}                                                                                 \
		);                                                                                    \
	}
