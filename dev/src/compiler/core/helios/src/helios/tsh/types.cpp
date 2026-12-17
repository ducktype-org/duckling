// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file types.cpp
 * @brief Implementation of the simpler kinds of types.
 *
 * This file is not included outside the Type System module and can thus have full knowledge of the
 * underlying implementation hierarchy.
 */

#include "types.hpp"

#include "abstract_type.hpp"
#include "expression_type.hpp"

#include <helios_private/tsh/abstract_type_impl.hpp>

#include <base/except/exceptions.hpp>

#include <algorithm>
#include <concepts>
#include <sstream>

namespace compiler::tsh {

#define toCPimpl(pimpl) (CPimpl(reinterpret_cast<const Impl*>(pimpl.get())))

	/******************\
	|    BASIC TYPES   |
	\******************/

	// All creation methods were moved to queries.cpp.

	/*******************\
	|   POINTER TYPES   |
	\*******************/

	Bits IntegralAbstractType::getSize() const { return toCPimpl(pimpl)->getSize(); }

	Bits FloatAbstractType::getSize() const { return toCPimpl(pimpl)->getSize(); }

	IntegralAbstractType::Signedness IntegralAbstractType::getSignedness() const {
		return toCPimpl(pimpl)->getSignedness();
	}

	ViewAccess RawPointerAbstractType::getAccess() const { return toCPimpl(pimpl)->getAccess(); }

	ValueType<> PointerAbstractType::getPointee() const { return toCPimpl(pimpl)->getPointee(); }

	AbstractType PointerAbstractType::getUnderlyingType() const {
		return toCPimpl(pimpl)->getUnderlyingType();
	}

	ValueType<> ManyPointerAbstractType::getPointee() const {
		return toCPimpl(pimpl)->getPointee();
	}

	AbstractType ManyPointerAbstractType::getUnderlyingType() const {
		return toCPimpl(pimpl)->getUnderlyingType();
	}

	ValueType<> CPointerAbstractType::getPointee() const { return toCPimpl(pimpl)->getPointee(); }

	AbstractType CPointerAbstractType::getUnderlyingType() const {
		return toCPimpl(pimpl)->getUnderlyingType();
	}

	ValueType<> SliceAbstractType::getElementType() const {
		return toCPimpl(pimpl)->getElementType();
	}

	ViewAccess PointerAbstractType::getAccess() const { return toCPimpl(pimpl)->getAccess(); }

	ViewAccess ManyPointerAbstractType::getAccess() const { return toCPimpl(pimpl)->getAccess(); }

	ViewAccess CPointerAbstractType::getAccess() const { return toCPimpl(pimpl)->getAccess(); }

	ViewAccess SliceAbstractType::getAccess() const { return toCPimpl(pimpl)->getAccess(); }

	base::Optional<ViewAccess> pointerViewAccess(const AbstractType type) {
		switch (type.getKind()) {
		case Kind::Pointer:
			return type.as<PointerAbstractType>().getAccess();
		case Kind::ManyPointer:
			return type.as<ManyPointerAbstractType>().getAccess();
		case Kind::CPointer:
			return type.as<CPointerAbstractType>().getAccess();
		case Kind::Slice:
			return type.as<SliceAbstractType>().getAccess();
		case Kind::RawPointer:
			return type.as<RawPointerAbstractType>().getAccess();
		default:
			return {};
		}
	}

	struct ReferenceConstructionRecord {
		AbstractType  underlying_type;
		ReferenceKind ref_kind;
		bool          leaking, nullable, unique;

		auto operator<=>(const ReferenceConstructionRecord&) const = default;
	};

	/*******************\
	|  COMPOSITE TYPES  |
	\*******************/

	const std::vector<ValueType<>>& TupleAbstractType::getComponents() const {
		return toCPimpl(pimpl)->getComponents();
	}

	std::vector<AbstractType> TupleAbstractType::getComponentAbstractTypes() const {
		const std::vector<ValueType<>>& components = getComponents();
		std::vector<AbstractType>       component_types;
		component_types.reserve(components.size());
		for (const auto& component: components) component_types.push_back(component.getType());
		return component_types;
	}

	bool TupleAbstractType::isTupleOfTypes() const {
		return std::ranges::all_of(getComponents(), [](const ValueType<>& component) {
			if (component.getRefKind() != ReferenceKind::Direct) return false;

			const Kind kind = component.getType().getKind();
			if (kind == Kind::Tuple)
				return TupleAbstractType{ component.getType() }.isTupleOfTypes();
			return kind == Kind::Meta || kind == Kind::Unit;
		});
	}

	struct FunctionConstructionRecord {
		std::vector<AbstractType> parameter_types;
		ExpressionType<>          result_type;
		bool                      pure, free;

		auto operator<=>(const FunctionConstructionRecord&) const = default;
	};

	const std::vector<ValueType<>>& FunctionAbstractType::getParameterTypes() const {
		return toCPimpl(pimpl)->getParameterTypes();
	}

	ValueType<> FunctionAbstractType::getResultType() const { return toCPimpl(pimpl)->getResult(); }

	bool FunctionAbstractType::isPure() const { return toCPimpl(pimpl)->isPure(); }

	FunctionKind FunctionAbstractType::getFunctionKind() const {
		return toCPimpl(pimpl)->getFunctionKind();
	}

	ValueType<> StaticArrayAbstractType::getElementType() const {
		return toCPimpl(pimpl)->getElementType();
	}

	TypeTemplateAbstractType::Source TypeTemplateAbstractType::getSource() const {
		return toCPimpl(pimpl)->getSource();
	}

	usize StaticArrayAbstractType::getSize() const { return toCPimpl(pimpl)->getSize(); }

	helios::SymID TemplateDeductionPlaceholderAbstractType::getTemplate() const {
		return toCPimpl(pimpl)->getTemplate();
	}

	usize TemplateDeductionPlaceholderAbstractType::getParameterIndex() const {
		return toCPimpl(pimpl)->getParameterIndex();
	}

	const TemplateDeductionPlaceholderAbstractType::PlaceholderKind&
		TemplateDeductionPlaceholderAbstractType::getPlaceholderKind() const {
		return toCPimpl(pimpl)->getPlaceholderKind();
	}

	/*****************\
	|  NOMINAL TYPES  |
	\*****************/

	const std::vector<ValueType<>>& VariantAbstractType::getUnderlyingTypes() const {
		return toCPimpl(pimpl)->getUnderlyingTypes();
	}

	ValueType<> VariantAbstractType::getMember(const usize index) const {
		return toCPimpl(pimpl)->getMember(index);
	}

	bool VariantAbstractType::representsOptionalType() const {
		return toCPimpl(pimpl)->representsOptionalType();
	}

	ValueType<> VariantAbstractType::getOptionalValueType() const {
		return toCPimpl(pimpl)->getOptionalValueType();
	}

	compiler::helios::SymID ClassAbstractType::getSymbol() const {
		return toCPimpl(pimpl)->getSymbol();
	}

	compiler::helios::SymbolABI ClassAbstractType::getABI(query::Context& ctx) const {
		return toCPimpl(pimpl)->getABI(ctx);
	}

	base::Optional<ClassAbstractType> ClassAbstractType::getBaseClassType(query::Context& ctx) const {
		return toCPimpl(pimpl)->getBaseClassType(ctx);
	}

	base::Optional<compiler::helios::SymID> ClassAbstractType::getBaseClassSymbol(
		query::Context& ctx
	) const {
		return toCPimpl(pimpl)->getBaseClassSymbol(ctx);
	}

	std::vector<ClassAbstractType> ClassAbstractType::getImplementedInterfaceTypes(
		query::Context& ctx
	) const {
		return toCPimpl(pimpl)->getImplementedInterfaceTypes(ctx);
	}

	std::vector<compiler::helios::SymID> ClassAbstractType::getImplementedInterfaceSymbols(
		query::Context& ctx
	) const {
		return toCPimpl(pimpl)->getImplementedInterfaceSymbols(ctx);
	}
}
