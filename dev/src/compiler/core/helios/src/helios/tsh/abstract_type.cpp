// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file abstract_type.cpp
 * @brief Implementation of AbstractType.
 */

#include "abstract_type.hpp"

#include <helios/tsh/queries/type_properties.hpp>
#include <helios_private/tsh/abstract_type_impl.hpp>

#include <base/except/exceptions.hpp>

#include <query_framework/standard_query/query_impl.hpp>

namespace compiler::tsh {
	[[nodiscard]]
	Kind AbstractType::getKind() const {
		return pimpl->getKind();
	}

	[[nodiscard]]
	CRef<TypeInterface> AbstractType::getInterface(query::Context& ctx) const {
		return pimpl->getInterface(ctx);
	}

	[[nodiscard]]
	CRef<query::QResult<TypeInterface>> AbstractType::getInterfaceResult(query::Context& ctx) const {
		return pimpl->getInterfaceResult(ctx);
	}

	[[nodiscard]]
	bool AbstractType::isSimple() const {
		return pimpl->isSimple();
	}

	const TypeProperties& AbstractType::getProperties(query::Context& ctx) const {
		return ctx.query<QueryTypeProperties>(*this)->valueOrThrow();
	}

	bool AbstractType::isTriviallyDestructible(query::Context& ctx) const {
		return getProperties(ctx).is_trivially_destructible;
	}

	bool AbstractType::isDefaultConstructible(query::Context& ctx) const {
		return getProperties(ctx).is_default_constructible;
	}

	bool AbstractType::isTriviallyZeroInitializable(query::Context& ctx) const {
		return getProperties(ctx).is_trivially_zero_initializable;
	}

	bool AbstractType::isCopyable(query::Context& ctx) const {
		return getProperties(ctx).is_copyable;
	}

	bool AbstractType::isTriviallyCopyable(query::Context& ctx) const {
		return getProperties(ctx).is_trivially_copyable;
	}

	const ComparisonSupport& AbstractType::getSupportedComparisons(query::Context& ctx) const {
		return getProperties(ctx).supported_comparisons;
	}

	bool AbstractType::isStringifiable(query::Context& ctx) const {
		return getProperties(ctx).is_stringifiable;
	}

	bool AbstractType::isHashable(query::Context& ctx) const {
		return getProperties(ctx).is_hashable;
	}

	bool AbstractType::carriesInformation(query::Context& ctx) const {
		return getProperties(ctx).carries_information;
	}

	[[nodiscard]]
	const std::string& AbstractType::toString() const {
		return pimpl->toString();
	}

	u64 AbstractType::queryUnstablePerfectHash() const { return u64(pimpl.get()); }

	void checkKindCast(const Kind actual, const Kind expected) {
		if (actual != expected) {
			CORE_PANIC(
				"Type cast between TypeAbstractType kinds failed. ",
				"A cast from ",
				base::enumToStr(actual),
				" to ",
				base::enumToStr(expected),
				" was attempted."
			);
		}
	}
}
