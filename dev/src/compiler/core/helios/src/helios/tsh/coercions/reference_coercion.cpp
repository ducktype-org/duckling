// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "reference_coercion.hpp"

#include <base/except/exceptions.hpp>

namespace compiler::tsh::coercions {
	ReferenceCoercion referenceCoercionRule(
		const ReferenceKind from, const ReferenceKind to, const CoercionMode mode
	) {
		using enum ReferenceKind;
		using enum ReferenceAdjustment;


		const auto legal = [](ReferenceAdjustment op, bool creates_new_value) -> ReferenceCoercion {
			return ReferenceCoercion{ .adjustment = op, .creates_new_value = creates_new_value };
		};

		const auto illegal = ReferenceCoercion::illegal();

		const bool implicit_ref_of
		    = mode == CoercionMode::ImplicitRefOf or mode == CoercionMode::ImplicitReadOnlyRefOf;

		switch (from) {
		case Direct:
			// `Direct` -> `Direct` copies.
			if (to == Direct) return legal(None, true);
			// `Direct` -> `Ref` takes the value by reference.
			if (to == Ref && implicit_ref_of) return legal(RefOf, false);
			return illegal;
		case Ref:
			// `Ref` -> `Direct` reads out the pointee, thus creates a new value.
			if (to == Direct) return legal(Deref, true);
			// `Ref` -> `Ref` just copies the reference.
			if (to == Ref) return legal(None, false);
			return illegal;
		case Box:
			// `Box` -> `Direct` reads out the pointee, thus creates a new value.
			if (to == Direct) return legal(Deref, true);
			// `Box` -> `Box` can either `move` the box or deep copy the existing one, thus it
			// creates a new value.
			if (to == Box) return legal(None, true);
			// `Box` -> `Ref` reborrows the pointee.
			if (to == Ref && implicit_ref_of) return legal(RefOf, false);
			return illegal;
		}

		CORE_UNREACHABLE();
	}

	std::string ReferenceCoercion::toString() const {
		if (not isLegal()) return "illegal";

		std::string out = [&]() -> std::string {
			switch (adjustment) {
			case ReferenceAdjustment::None:
				return "none";
			case ReferenceAdjustment::Deref:
				return "deref";
			case ReferenceAdjustment::RefOf:
				return "ref of";
			case ReferenceAdjustment::Illegal:
				break;
			}
			CORE_UNREACHABLE();
		}();
		if (creates_new_value) out += ", new value";
		return out;
	}
}
