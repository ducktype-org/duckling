// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include <ctv/ctv_fd.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/abstract_type.hpp>
#include <helios/tsh/value_type.hpp>

#include <hashing/hash_algorithm_utils.hpp>
#include <query_framework/query_int.hpp>
#include <query_framework/query_result.hpp>
#include <string_id/string_id.hpp>

namespace compiler::helios::mangler {

	std::string mangleCTV(query::Context& ctx, const compiler::ctv::CompileTimeValue& value);

	namespace special_symbol_keys {
		struct LIRModuleID {
			base::StrID id;

			constexpr auto operator<=>(const LIRModuleID& other) const = default;

			friend auto hashDecompose(const LIRModuleID& self) { return std::tie(self.id); }
		};
	}

	/**
	 * @brief Special symbols may require different keys
	 */
	enum class ManglingSymbolKind {
		Standard,                   // helios::SymID
		ModuleConstructor,          // special_symbol_keys::LIRModuleID
		ModuleDestructor,           // special_symbol_keys::LIRModuleID
		GlobalVariableConstructor,  // helios::SymID
		GlobalVariableDestructor,   // helios::SymID
	};

	using ManglingSymbolKey = std::variant<SymID, special_symbol_keys::LIRModuleID>;

	struct KeyOf_MangledSymbol final {
		ManglingSymbolKey           symbol_key;
		ManglingSymbolKind          kind                    = ManglingSymbolKind::Standard;
		u64                         mangling_scheme_version = 0;
		base::Optional<std::string> additional_metadata     = std::nullopt;

		friend void addToHash(
			hashing::hash_algorithm auto& h, const KeyOf_MangledSymbol& k
		) RELEASE_NOEXCEPT;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const;
	};

	/**
	 * @brief Gets the mangled name of a symbol from SymID.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QueryMangledSymbol, KeyOf_MangledSymbol, base::StrID, ({ .uses_qresult = false }));

	/**
	 * @brief Gets the mangled name of a type. The type can either be AbstractType or ValueType.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QueryMangledType, tsh::ValueType<>, CRef<query::QResult<base::StrID>>, ({}));

	base::StrID getSimpleMangledName(query::Context& ctx, SymID sym_id);

	template<ManglingSymbolKind Kind, class SpecialSymbolKey>
	base::StrID getSpecialMangledName(query::Context& ctx, SpecialSymbolKey key);

	template<>
	base::StrID getSpecialMangledName<ManglingSymbolKind::ModuleConstructor>(
		query::Context& ctx, special_symbol_keys::LIRModuleID mod_id
	);

	template<>
	base::StrID getSpecialMangledName<ManglingSymbolKind::ModuleDestructor>(
		query::Context& ctx, special_symbol_keys::LIRModuleID mod_id
	);

	template<>
	base::StrID getSpecialMangledName<ManglingSymbolKind::GlobalVariableConstructor>(
		query::Context& ctx, SymID sym_id
	);

	template<>
	base::StrID getSpecialMangledName<ManglingSymbolKind::GlobalVariableDestructor>(
		query::Context& ctx, SymID sym_id
	);
}
