// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "symbol_id.hpp"

#include <helios/symbols/query_type_symbol_data.hpp>
#include <helios/symbols/symbol_kind.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/types.hpp>
#include <helios_private/symbols/symbol_data.hpp>
#include <helios_private/templates/templates.hpp>

#include <base/collections/optional.hpp>
#include <base/except/exceptions.hpp>

namespace compiler::helios {

	u64 SymID::queryUnstablePerfectHash() const { return ref->id.asInt(); }

	tsh::ClassAbstractType classMemberOwner(const SymID member) {
		CORE_ASSERT(isClassMember(kind(member)), "Expected a member of a class symbol.");
		return typeMemberOwner(member).as<tsh::ClassAbstractType>();
	}

	bool isStaticField(query::Context& ctx, const SymID symbol) {
		if (kind(symbol) != SymbolKind::Field) return false;
		return getClassMemberSpecifiers(ctx, symbol).is_static;
	}

	bool isStaticMethod(query::Context& ctx, const SymID symbol) {
		if (kind(symbol) != SymbolKind::Method) return false;
		return getClassMemberSpecifiers(ctx, symbol).is_static;
	}

	bool isInstanceMember(
		query::Context& ctx, const SymID symbol, base::Optional<tsh::AbstractType> receiver_type
	) {
		if_opt_none(receiver_type) {
			const auto& member_data = getSymRef(symbol)->maybe_type_member_data;
			if (member_data.empty()) return false;
			receiver_type = member_data->owner_type;
		}

		const auto interface = receiver_type->getInterface(ctx);
		auto       element   = interface->getElementBySym(symbol);
		if (element.empty()) element = interface->getElementBySym(templates::unbakedSymbol(symbol));
		return element.has_value() and element.value()->isInstanceMember();
	}

	tsh::AbstractType typeMemberOwner(const SymID member) {
		if_opt_some(getSymRef(member)->maybe_type_member_data, member_data) {
			return member_data.owner_type;
		}
		CORE_PANIC("Symbol `", name(member).strView(), "` is not a member of a type.");
	}
}
