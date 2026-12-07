// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "access.hpp"

#include "packages.hpp"

#include <base/collections/hashmap.hpp>

#include <hashing/add_to_hash.hpp>
#include <hashing/component_hash.hpp>
#include <hashing/hash.hpp>
#include <hashing/hashing_algorithms.hpp>
#include <query_framework/input_query/query_input.hpp>
#include <query_framework/input_query/query_input_impl.hpp>
#include <query_framework/query_metadata/declare_metadata.hpp>
#include <query_framework/standard_query/query_cache_macros.hpp>

#include <unordered_set>

namespace compiler::frontend::packages {

	// The side inputs below are registered only by the AccessLocked classes of this file, and their
	// inputs are collected only by collectPackageInputData, so they are not declared in a header.

	/**
	 * @brief Side input query registering a dependency on a package.
	 * Key is the (pre-computed) package hash. See KeyOf_PackageSideInput.
	 */
	DECLARE_QUERY_SIDE_INPUT(QueryPackageSideInput, KeyOf_PackageSideInput)

	/**
	 * @brief Side input query registering a dependency on a package's dependency-count.
	 * Triggered by PackageDependenciesAccessLocked::unlock.
	 */
	DECLARE_QUERY_SIDE_INPUT(
		QueryPackageDependencyCountSideInput, KeyOf_PackageDependencyCountSideInput
	)

	/**
	 * @brief Side input query registering a dependency on a (package, alias) lookup edge.
	 * Records whether the alias resolves to a dependency in the owner package and which package
	 * id it points to (if any). Used by PackageInfo::getPackageDependencyByAlias.
	 */
	DECLARE_QUERY_SIDE_INPUT(
		QueryPackageDependencyAliasSideInput, KeyOf_PackageDependencyAliasSideInput
	)

	/**
	 * @brief Metadata storing KeyOf_PackageDependencyAliasSideInput for incremental driver init.
	 * Added during the provide call of QueryPackageDependencyAliasSideInput.
	 */
	DECLARE_METADATA(PackageDependencyAliasLookup, KeyOf_PackageDependencyAliasSideInput);

	/**
	 * @brief Side input query registering a dependency on a package's name.
	 * Triggered by PackageNameAccessLocked::unlock.
	 */
	DECLARE_QUERY_SIDE_INPUT(QueryPackageNameSideInput, KeyOf_PackageNameSideInput)

	/**
	 * @brief Side input query registering a dependency on a lookup of a package by its id.
	 * Records whether a package with the given id is loaded. Used by PackageLookupAccessLocked.
	 */
	DECLARE_QUERY_SIDE_INPUT(QueryPackageLookupSideInput, KeyOf_PackageLookupSideInput)

	/**
	 * @brief Metadata storing KeyOf_PackageLookupSideInput for incremental driver init.
	 * Added during the provide call of QueryPackageLookupSideInput.
	 */
	DECLARE_METADATA(PackageLookup, KeyOf_PackageLookupSideInput);

	query::QueryStableHash KeyOf_PackageSideInput::queryStablePerfectHash() const {
		return package_hash;
	}

	query::QueryStableHash KeyOf_PackageDependencyCountSideInput::queryStablePerfectHash() const {
		return stable_hash;
	}

	KeyOf_PackageDependencyCountSideInput KeyOf_PackageDependencyCountSideInput::computeHash(
		base::StrID package_id, usize count
	) {
		return KeyOf_PackageDependencyCountSideInput{
			hashing::justHash<hashing::SHA256>(package_id, static_cast<u64>(count))
		};
	}

	query::QueryStableHash KeyOf_PackageNameSideInput::queryStablePerfectHash() const {
		return stable_hash;
	}

	KeyOf_PackageNameSideInput KeyOf_PackageNameSideInput::computeHash(
		base::StrID package_id, base::StrID name
	) {
		return KeyOf_PackageNameSideInput{ hashing::justHash<hashing::SHA256>(package_id, name) };
	}

	query::QueryStableHash KeyOf_PackageDependencyAliasSideInput::queryStablePerfectHash() const {
		hashing::ComponentHash::HashAlg hasher;
		hashing::addToHash(hasher, package_hash);
		hashing::addToHash(hasher, alias);
		hashing::addToHash(hasher, target_package_id.has_value());
		if (target_package_id.has_value()) hashing::addToHash(hasher, target_package_id.value());
		return hasher.finalize();
	}

	query::QueryStableHash KeyOf_PackageLookupSideInput::queryStablePerfectHash() const {
		return hashing::justHash<hashing::SHA256>(package_id, found);
	}

	void KeyOf_PackageLookupSideInput::prettyPrint(std::ostream& os) const {
		os << "KeyOf_PackageLookupSideInput {\n";
		os << "  package_id: " << package_id.strView() << "\n";
		os << "  found: " << (found ? "true" : "false") << "\n";
		os << "}\n";
	}

	void KeyOf_PackageDependencyAliasSideInput::prettyPrint(std::ostream& os) const {
		os << "KeyOf_PackageDependencyAliasSideInput {\n";
		os << "  package_hash: " << package_hash.toStringHex() << "\n";
		os << "  alias: " << alias.strView() << "\n";
		os << "  found: " << (found ? "true" : "false") << "\n";
		if (target_package_id.has_value())
			os << "  target_package_id: " << target_package_id.value().strView() << "\n";
		os << "}\n";
	}

	IMPLEMENT_QUERY_SIDE_INPUT(QueryPackageSideInput);
	IMPLEMENT_QUERY_SIDE_INPUT(QueryPackageDependencyCountSideInput);

	IMPLEMENT_QUERY_SIDE_INPUT_WITH_LOGIC(QueryPackageDependencyAliasSideInput, ctx, key, {
		ctx.addMetadataIfNotExists<metadata_PackageDependencyAliasLookup>(key);
	});

	IMPLEMENT_QUERY_SIDE_INPUT(QueryPackageNameSideInput);

	IMPLEMENT_QUERY_SIDE_INPUT_WITH_LOGIC(QueryPackageLookupSideInput, ctx, key, {
		ctx.addMetadataIfNotExists<metadata_PackageLookup>(key);
	});

	PackageDependenciesAccessLocked::PackageDependenciesAccessLocked(
		base::StrID owner_package_id, std::vector<PackageDependencyAccessLocked> dependencies
	):
		  m_owner_package_id(owner_package_id),
		  m_dependencies(std::move(dependencies)) {}

	std::vector<PackageDependencyAccessLocked> PackageDependenciesAccessLocked::unlock(
		query::Context& ctx
	) const {
		ctx.query<QueryPackageDependencyCountSideInput>(
			KeyOf_PackageDependencyCountSideInput::computeHash(
				m_owner_package_id, m_dependencies.size()
			)
		);
		return m_dependencies;
	}

	std::vector<PackageDependencyAccessLocked> PackageDependenciesAccessLocked::illegalAccess(
	) const {
		return m_dependencies;
	}

	PackageDependencyAccess PackageDependencyAccessLocked::unlock(query::Context& ctx) const {
		ctx.query<QueryPackageDependencyAliasSideInput>(KeyOf_PackageDependencyAliasSideInput{
			.package_hash      = PackageInfo::computeHash(m_owner_package_id),
			.alias             = m_alias,
			.found             = true,
			.target_package_id = m_target_package_id,
		});
		return illegalAccess();
	}

	PackageAccess PackageAccessLocked::unlock(query::Context& ctx) const {
		ctx.query<QueryPackageSideInput>(KeyOf_PackageSideInput{
			PackageInfo::computeHash(m_package_id) });
		return PackageAccess(m_package_id);
	}

	base::Optional<PackageAccessLocked> PackageDependencyAliasAccessLocked::unlock(query::Context& ctx
	) const {
		ctx.query<QueryPackageDependencyAliasSideInput>(KeyOf_PackageDependencyAliasSideInput{
			.package_hash      = PackageInfo::computeHash(m_owner_package_id),
			.alias             = m_alias,
			.found             = m_dependency_package_id.has_value(),
			.target_package_id = m_dependency_package_id,
		});
		if (!m_dependency_package_id.has_value()) return {};
		return PackageAccessLocked(*m_dependency_package_id);
	}

	base::Optional<PackageAccessLocked> PackageDependencyAliasAccessLocked::illegalAccess() const {
		if (!m_dependency_package_id.has_value()) return {};
		return PackageAccessLocked(*m_dependency_package_id);
	}

	base::StrID PackageNameAccessLocked::unlock(query::Context& ctx) const {
		ctx.query<QueryPackageNameSideInput>(
			KeyOf_PackageNameSideInput::computeHash(m_package_id, m_name)
		);
		return m_name;
	}

	base::Optional<PackageAccessLocked> PackageLookupAccessLocked::unlock(query::Context& ctx
	) const {
		ctx.query<QueryPackageLookupSideInput>(KeyOf_PackageLookupSideInput{
			.package_id = m_package_id,
			.found      = m_found,
		});
		return illegalAccess();
	}

	base::Optional<PackageAccessLocked> PackageLookupAccessLocked::illegalAccess() const {
		if (!m_found) return {};
		return PackageAccessLocked(m_package_id);
	}

	namespace {
		/**
		 * @brief Get metadata of type @p Metadata from either the previous or the current graph,
		 * keeping only entries attached to nodes of @p SideInput.
		 */
		template<typename Metadata, typename SideInput>
		auto lookupsOf(bool from_previous_metadata) {
			auto all = from_previous_metadata
			             ? query::external::getMetadataFromAllPrevNodes<Metadata>()
			             : query::external::getMetadataFromAllCurrentNodes<Metadata>();
			// Metadata may be attached to other query types as well.
			std::erase_if(all, [](const auto& lookup) {
				return lookup.input_data.q_id != SideInput::getID();
			});
			return all;
		}
	}

	void collectPackageInputData(
		const std::vector<PackageInfo>&          packages,
		bool                                     from_previous_metadata,
		std::vector<query::external::InputData>& out
	) {
		base::HashMap<hashing::ComponentHash::HashType, const PackageInfo*> by_hash;
		std::unordered_set<base::StrID>                                     ids;

		for (const auto& package: packages) {
			by_hash.put(package.getPackageHash(), &package);
			ids.insert(package.getPackageID());

			out.emplace_back(
				QueryPackageSideInput::getID(),
				KeyOf_PackageSideInput{ package.getPackageHash() }.queryStablePerfectHash()
			);
			out.emplace_back(
				QueryPackageDependencyCountSideInput::getID(),
				KeyOf_PackageDependencyCountSideInput::computeHash(
					package.getPackageID(), package.getDependencies().illegalAccess().size()
				)
					.queryStablePerfectHash()
			);
			out.emplace_back(
				QueryPackageNameSideInput::getID(),
				KeyOf_PackageNameSideInput::computeHash(
					package.getPackageID(), package.getName().illegalAccess()
				)
					.queryStablePerfectHash()
			);
		}

		for (const auto& lookup:
		     lookupsOf<metadata_PackageDependencyAliasLookup, QueryPackageDependencyAliasSideInput>(
				 from_previous_metadata
			 )) {
			const auto& key   = lookup.value->value;
			auto        owner = by_hash.atMaybe(key.package_hash);
			// Owner package no longer exists -> the lookup node stays red.
			if (not owner.has_value()) continue;

			auto target = (*owner.value())->getPackageDependencyByAlias(key.alias).illegalAccess();
			const bool found = target.has_value();
			if (found != key.found) continue;
			if (found && target.value().illegalAccess().getID() != key.target_package_id.value())
				continue;

			// Lookup result is unchanged -> reuse the stored InputData.
			out.emplace_back(lookup.input_data);
		}

		for (const auto& lookup:
		     lookupsOf<metadata_PackageLookup, QueryPackageLookupSideInput>(from_previous_metadata
		     )) {
			// Lookup result is unchanged -> reuse the stored InputData.
			if (ids.contains(lookup.value->value.package_id) == lookup.value->value.found)
				out.emplace_back(lookup.input_data);
		}
	}

}  // namespace compiler::frontend::packages
