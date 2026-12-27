// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include "ctv.hpp"

#include <ctv/numeric_value.hpp>
#include <helios/tsh/queries/types.hpp>
#include <helios/tsh/types.hpp>

#include <base/str/str_utils.hpp>

#include <hashing/add_to_hash.hpp>
#include <hashing/hashing_algorithms.hpp>
#include <query_framework/context/context.hpp>
#include <string_id/string_id.hpp>

#include <vm/core/vmvalue/ivmvalue.hpp>

#include <format>
#include <span>
#include <sstream>
#include <string>
#include <type_traits>
#include <variant>

namespace compiler::ctv {
	const CompileTimeValue::Storage& CompileTimeValue::getStorage() const { return value; }

	CompileTimeValue::TypeTuple::TypeTuple(std::vector<Element> elements):
		  elements(std::move(elements)) {
		// We require at least one element to distinguish it from UnitCTV, which has zero
		// elements. A one element tuple is written `(T,)`, a single CTV in parentheses is not a
		// tuple.
		CORE_ASSERT(not this->elements.empty(), "TypeTuple must have at least one element");
	}

	CompileTimeValue::TypeTuple::Element CompileTimeValue::TypeTuple::elementFromCtv(
		const CompileTimeValue& ctv
	) {
		variant_match(ctv.getStorage()) {
			variant_case(tsh::ValueType<>, type) { return type; }
			variant_case_novalue(UnitCTV) { return UnitCTV{}; }
			variant_case(TypeTuple, tuple) { return tuple; }
			variant_default { CORE_PANIC("Only types, units and type tuples are tuple elements."); }
		}
		CORE_UNREACHABLE();
	}

	CompileTimeValue CompileTimeValue::TypeTuple::elementToCtv(const Element& element) {
		variant_match(element) {
			variant_case(tsh::ValueType<>, type) { return CompileTimeValue{ type }; }
			variant_case_novalue(UnitCTV) { return CompileTimeValue{ UnitCTV{} }; }
			variant_case(TypeTuple, tuple) { return CompileTimeValue{ tuple }; }
		}
		CORE_UNREACHABLE();
	}

	bool CompileTimeValue::TypeTuple::isValid(const tsh::ValueType<>& tuple_type) {
		return tuple_type.getRefKind() == tsh::ReferenceKind::Direct
		    && tuple_type.getType().getKind() == tsh::Kind::Tuple
		    && tsh::TupleAbstractType{ tuple_type.getType() }.isTupleOfTypes();
	}

	base::Bit256 CompileTimeValue::queryUnstablePerfectHash() const {
		hashing::SHA256 hasher;
		hashing::addToHash(hasher, value.index());

		variant_match(value) {
			variant_case(bool, val) { hashing::addToHash(hasher, val); }
			variant_case(NumericValue, val) {
				hashing::addToHash(hasher, val.getStorage().index());
				VISIT(val.getStorage(), inner_value, hashing::addToHash(hasher, inner_value););
			}
			variant_case(char, c) { hashing::addToHash(hasher, c); }
			variant_case(CharSliceValue, val) { hashing::addToHash(hasher, val.value); }
			variant_case(StringClassValue, val) { hashing::addToHash(hasher, val.value); }
			variant_case_novalue(UnitCTV) {
				// nothing to add to hash
			}
			variant_case(TypeTuple, tuple) {
				hashing::addToHash(hasher, tuple.getElements().size());
				for (const auto& element: tuple.getElements()) {
					const auto element_ctv = TypeTuple::elementToCtv(element);
					hashing::addToHash(hasher, element_ctv.queryUnstablePerfectHash());
				}
			}
			variant_case(tsh::ValueType<>, val) {
				hashing::addToHash(hasher, val.queryUnstablePerfectHash());
			}
			variant_case(TypeOperator, type_operator) {
				hashing::addToHash(hasher, type_operator.kind.index());
				if (const auto* placeholder
				    = std::get_if<TypeOperator::Placeholder>(&type_operator.kind)) {
					hashing::addToHash(
						hasher, placeholder->template_decl.queryUnstablePerfectHash()
					);
					hashing::addToHash(hasher, placeholder->parameter_index);
				}
			}
			variant_case(VMValue, vm_value) {
				hashing::addToHash(hasher, vm_value.type.queryUnstablePerfectHash());
				hashing::addToHash(
					hasher,
					std::span<const byte>(
						vm_value.val->getBytes(),
						static_cast<usize>(vm_value.val->getDataSize().asInt())
					)
				);
			}
			variant_default { CORE_PANIC("Unhandled CTV type in CTV::queryUnstablePerfectHash"); }
		}

		return hasher.finalize();
	}

	std::string CompileTimeValue::toString() const {
		variant_match(value) {
			variant_case(bool, val) { return val ? "true" : "false"; }
			variant_case(NumericValue, val) { return val.toString(); }
			variant_case(char, c) { return "'" + base::escapeString(std::string{ c }) + "'"; }
			variant_case(CharSliceValue, val) {
				return "\"" + base::escapeString(val.value.str()) + "\"";
			}
			variant_case(StringClassValue, val) {
				return "\"" + base::escapeString(val.value.str()) + "\".toString()";
			}
			variant_case_novalue(UnitCTV) { return "()"; }
			variant_case(TypeTuple, tuple) {
				std::stringstream ss;
				const auto&       elements = tuple.getElements();
				ss << "(" << TypeTuple::elementToCtv(elements.at(0)).toString();
				for (usize i = 1; i < elements.size(); i++)
					ss << ", " << TypeTuple::elementToCtv(elements.at(i)).toString();
				if (elements.size() == 1) ss << ",";
				ss << ")";
				return ss.str();
			}
			variant_case(tsh::ValueType<>, val) { return val.toString(); }
			variant_case(TypeOperator, type_operator) {
				variant_match(type_operator.kind) {
					variant_case_novalue(TypeOperator::Direct) { return "typeoperator(ident)"; }
					variant_case_novalue(TypeOperator::Ref) { return "typeoperator(ref)"; }
					variant_case_novalue(TypeOperator::Box) { return "typeoperator(box)"; }
					variant_case(TypeOperator::Placeholder, placeholder) {
						return base::strConcat(
							"typeoperator(placeholder ",
							std::to_string(placeholder.parameter_index),
							")"
						);
					}
				}
				CORE_UNREACHABLE();
			}
			variant_case(VMValue, vm_value) {
				std::stringstream ss;
				ss << "type: `" << vm_value.type.toString() << "`\n";
				vm_value.val->dprint(ss);
				return ss.str();
			}
			variant_default {
				throw base::NotYetImplemented("Converting other CTV types to string");
			}
		}
		return "";
	}

	std::string CompileTimeValue::toDisplayString(query::Context& ctx) const {
		variant_match(value) {
			variant_case(tsh::ValueType<>, type) { return type.sourceTypeName(ctx); }
			variant_case(NumericValue, number) {
				return std::visit(
					[&](const auto stored) -> std::string {
						if constexpr (std::is_floating_point_v<decltype(stored)>)
							return std::format(
								"{}{}",
								stored,
								std::is_same_v<decltype(stored), const f32> ? "f32" : "f64"
							);
						else
							return number.toString();
					},
					number.getStorage()
				);
			}
			variant_case_novalue(VMValue) {
				// @TODO: #3774 Pretty print the VMValue instead of dumping it.
				return "";
			}
		}
		return toString();
	}

	tsh::ValueType<> CompileTimeValue::getTypeOfStoredValue(query::Context& ctx) const {
		variant_match(value) {
			variant_case_novalue(bool) { return tsh::ValueType<>::direct(tsh::getBoolType()); }
			variant_case(NumericValue, numeric) { return numeric.getTypeOfStoredValue(ctx); }
			variant_case_novalue(char) { return tsh::ValueType<>::direct(tsh::getCharType()); }
			variant_case_novalue(CharSliceValue) {
				return tsh::ValueType<>::direct(tsh::getCharSliceType(ctx));
			}
			variant_case_novalue(StringClassValue) {
				CORE_ASSERT(
					tsh::isStringTypePresent(ctx),
					"A String CTV cannot exist without the String type."
				);
				return tsh::ValueType<>::direct(tsh::getStringType(ctx));
			}
			variant_case_novalue(UnitCTV) { return tsh::ValueType<>::direct(tsh::getUnitType()); }
			variant_case(TypeTuple, tuple) {
				std::vector<tsh::ValueType<>> component_types;
				component_types.reserve(tuple.getElements().size());
				for (const auto& element: tuple.getElements())
					component_types.push_back(
						TypeTuple::elementToCtv(element).getTypeOfStoredValue(ctx)
					);

				return tsh::ValueType<>::direct(
					ctx.query<tsh::QueryTupleType>({ std::move(component_types) })
				);
			}

			variant_case(tsh::ValueType<>, val) {
				return tsh::ValueType<>::direct(tsh::getMetaType());
			}
			variant_case(VMValue, vm_value) { return vm_value.type; }
			variant_case_novalue(TypeOperator) {
				return tsh::ValueType<>::direct(tsh::getTypeOperatorType(ctx));
			}
		}
		CORE_UNREACHABLE();
	}
}
