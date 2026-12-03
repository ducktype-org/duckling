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

// NOLINTBEGIN: linter assumes it's a function like macro
/**
 * @brief Explicitly instantiate the `checkDynamicCast` template.
 * @param ClassName The class name from the `AbstractType` hierarchy.
 */
#define INSTANTIATE_CHECKED_CAST(ClassName)                                               \
	template ClassName::CPimpl         checkDynamicCast<ClassName>(AbstractType::CPimpl); \
	template base::Optional<ClassName> AbstractType::tryAs<ClassName>() const;

// NOLINTEND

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

	bool RawPointerAbstractType::isMutable() const { return toCPimpl(pimpl)->isMutable(); }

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

	const base::Optional<ValueType<>>& TemplateDeductionPlaceholderAbstractType::getOperand() const {
		return toCPimpl(pimpl)->getOperand();
	}

	TemplateDeductionPlaceholderAbstractType::PlaceholderKind
		TemplateDeductionPlaceholderAbstractType::getPlaceholderKind() const {
		return getOperand().has_value() ? PlaceholderKind::RefKind : PlaceholderKind::TemplateType;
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

	base::Optional<ClassAbstractType> ClassAbstractType::getBaseClassType(query::Context& ctx
	) const {
		return toCPimpl(pimpl)->getBaseClassType(ctx);
	}

	base::Optional<compiler::helios::SymID> ClassAbstractType::getBaseClassSymbol(query::Context& ctx
	) const {
		return toCPimpl(pimpl)->getBaseClassSymbol(ctx);
	}

	std::vector<ClassAbstractType> ClassAbstractType::getImplementedInterfaceTypes(query::Context& ctx
	) const {
		return toCPimpl(pimpl)->getImplementedInterfaceTypes(ctx);
	}

	std::vector<compiler::helios::SymID> ClassAbstractType::getImplementedInterfaceSymbols(
		query::Context& ctx
	) const {
		return toCPimpl(pimpl)->getImplementedInterfaceSymbols(ctx);
	}

	template<std::derived_from<AbstractType> TYPE_AbstractType>
	typename TYPE_AbstractType::CPimpl checkDynamicCast(const AbstractType::CPimpl pimpl) {
		auto result = dynamic_cast<const typename TYPE_AbstractType::Impl*>(pimpl.get());
		if (result == nullptr) {
			CORE_PANIC(
				"Type cast between TypeAbstractType kinds failed. ",
				"A cast from ",
				base::enumToStr(pimpl->getKind()),
				" to ",
				base::enumToStr(TYPE_AbstractType::Impl::STATIC_KIND),
				" was attempted."
			);
		}
		return result;
	}

	template<std::derived_from<AbstractType> ABSTRACT_TYPE>
	base::Optional<ABSTRACT_TYPE> AbstractType::tryAs() const {
		if (dynamic_cast<const typename ABSTRACT_TYPE::Impl*>(pimpl.get()) == nullptr) return {};
		return ABSTRACT_TYPE(*this);
	}

	INSTANTIATE_CHECKED_CAST(UnitAbstractType)
	INSTANTIATE_CHECKED_CAST(VoidAbstractType)
	INSTANTIATE_CHECKED_CAST(ByteAbstractType)
	INSTANTIATE_CHECKED_CAST(BoolAbstractType)
	INSTANTIATE_CHECKED_CAST(CharAbstractType)
	INSTANTIATE_CHECKED_CAST(IntegralAbstractType)
	INSTANTIATE_CHECKED_CAST(FloatAbstractType)
	INSTANTIATE_CHECKED_CAST(RawPointerAbstractType)
	INSTANTIATE_CHECKED_CAST(PointerAbstractType)
	INSTANTIATE_CHECKED_CAST(ManyPointerAbstractType)
	INSTANTIATE_CHECKED_CAST(CPointerAbstractType)
	INSTANTIATE_CHECKED_CAST(SliceAbstractType)
	INSTANTIATE_CHECKED_CAST(TupleAbstractType)
	INSTANTIATE_CHECKED_CAST(FunctionAbstractType)
	INSTANTIATE_CHECKED_CAST(StaticArrayAbstractType)
	INSTANTIATE_CHECKED_CAST(VariantAbstractType)
	INSTANTIATE_CHECKED_CAST(ClassAbstractType)
	INSTANTIATE_CHECKED_CAST(NamespaceAbstractType)
	INSTANTIATE_CHECKED_CAST(ModuleAbstractType)
	INSTANTIATE_CHECKED_CAST(MetaAbstractType)
	INSTANTIATE_CHECKED_CAST(TypeTemplateAbstractType)
	INSTANTIATE_CHECKED_CAST(TemplateDeductionPlaceholderAbstractType)
}
