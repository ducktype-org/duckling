// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/abstract_type.hpp>
#include <helios/tsh/type_interface.hpp>
#include <helios/tsh/types.hpp>

#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>
#include <string_id/string_id.hpp>

namespace compiler::helios {
	struct ClassMemberSpecifiersResult {
		SymID                                 sym;
		base::Optional<tsh::MemberVisibility> visibility_opt;
		bool                                  is_static;
	};

	/**
	 * @brief Visibility and `global` specifiers of a class member. Logs an error for every
	 * repeated specifier (`public public`, `public private`, `global global`) and then fails the
	 * calling query.
	 */
	ClassMemberSpecifiersResult getClassMemberSpecifiers(query::Context& ctx, SymID sym);

	/**
	 * @brief Struct returned by the `QueryClassSymbolData` query.
	 */
	struct ClassSymbolData {
		/**
		 * @brief Name of the class in the source code.
		 */
		base::StrID name;

		/**
		 * @brief Type interface of the class.
		 */
		tsh::TypeInterface declared_interface;

		// =============== Precomputed type properties ===============

		bool is_trivially_destructible;
		bool is_default_constructible;
		bool is_trivially_zero_initializable;
		bool is_copyable;
		bool is_trivially_copyable;
		bool copy_carries_ref_mut;
		bool carries_information;

		// =============== Currently unused ===============
		/**
		 * @brief Class's base class.
		 */
		base::Optional<tsh::AbstractType> base;
		/**
		 * @brief Class's implemented interfaces.
		 */
		std::vector<tsh::AbstractType> implements;
	};

	using QueryClassSymbolData_Result = query::QResult<ClassSymbolData>;

	/**
	 * @brief Query all the information about a class definition.
	 * Panics if the given `SymID` is not a class.
	 * More information on `ClassSymbolData` in its definition.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QueryClassSymbolData, SymID, CRef<QueryClassSymbolData_Result>, ({}))

	/**
	 * @brief Struct returned by the `QueryTupleTypeData` query.
	 */
	struct TupleTypeData {
		/**
		 * @briefTuple's generated fields.
		 */
		std::vector<SymID> members;
	};

	using QueryTupleTypeData_Result = query::QResult<TupleTypeData>;

	/**
	 * @brief Query all the information about a class definition.
	 * Panics if the given `SymID` is not a class.
	 * More information on `ClassSymbolData` in its definition.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QueryTupleTypeData, tsh::TupleAbstractType, CRef<QueryTupleTypeData_Result>, ({}))

	struct SliceTypeData {
		SymID ptr;
		SymID len;
	};

	/**
	 * @brief Query field symbols of a slice type.
	 * Panics if the given type is not a slice.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QuerySliceTypeData, tsh::SliceAbstractType, CRef<SliceTypeData>, ({ .uses_qresult = false })
	)

	/**
	 * @brief Translates a @p field of one type for the same field in a type which only differs in
	 * mutability.
	 *
	 * Problem:
	 * Tuple and slice fields are compiler generated for each type separately. This means `(ref mut
	 * i64, i32)` and `(ref i64, i32)` are different types with a different `SymID` representing
	 * e.g. `_1`. This is causes problems, since such tuples and slices (`slice mut T` -> `slice T`)
	 * are freely coerced into each other or have their view accesses stripped when reached from
	 * behind a read only reference or a slice.
	 *
	 * For example:
	 * `fun foo(r: ref ((ref mut i64, i32), i32)) -> i64 = h._1._1;`
	 * - Field `h._1` is read through a read-only ref, so HELIoS sees it as `(ref i64, i32)`(with
	 * the `mut` stripped).
	 * - The second `_1` will be taken from the `(ref i64, i32)` type, but in MIR sees the value as
	 *   `(ref mut i64, i32)`, so such access will then panic in `getLayoutIndexOfFieldSymbol` since
	 *   the symbol of the field is not associated with the tuple symbol. Same goes for slices.
	 *
	 * The "a little hacky" solution:
	 * - We take the @p field and the actual @p type (in the example case that would be
	 *   `(ref i64, i32)`), check the index of the field in the real type (lets call it T) it
	 *   belongs to (in the example case that would be `(ref mut i64, i32)`.
	 * - Check that both @p type and T differ only in mutability.
	 * - Retrieve the proper field symbol from @p type by the index.
	 */
	[[nodiscard]] SymID fieldInType(query::Context& ctx, SymID field, const tsh::AbstractType& type);
}
