// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#pragma once

#include "lookup_result.hpp"

#include <frontend/module_tree/module_id.hpp>
#include <frontend/pst_parser/access/source_position_locked.hpp>
#include <helios/scope_id.hpp>
#include <helios/symbols/symbol_id.hpp>
#include <helios/tsh/abstract_type.hpp>

#include <base/collections/optional.hpp>
#include <base/pointers/box.hpp>

#include <diagnostic/stable_position.hpp>
#include <query_framework/query_result.hpp>

#include <functional>
#include <variant>

namespace compiler::helios {

	/**
	 * @brief Logs that no symbol named @p name was found by the lookup at @p error_position.
	 */
	void logSymbolNotFound(query::Context& ctx, dia::StablePosition error_position, base::StrID name);

	/**
	 * @brief Logs that the lookup at @p error_position found only the inaccessible symbols of
	 * @p result, with a note at the declaration of each.
	 */
	void logInaccessibleSymbols(
		query::Context& ctx, dia::StablePosition error_position, const LookupResult& result
	);

	/**
	 * @brief Helper structure for lookup errors.
	 */
	struct LookupErrorArgs final {
		dia::StablePosition error_position;

		/**
		 * @brief Logs the error when no symbol of the looked-up name exists. The other errors,
		 * inaccessible and ambiguous symbols, are always reported in the same way.
		 */
		std::function<void(query::Context&, dia::StablePosition, base::StrID)> log_not_found
		    = &logSymbolNotFound;

		LookupErrorArgs(dia::StablePosition error_position): error_position(error_position) {}

		LookupErrorArgs(
			dia::StablePosition                                                    error_position,
			std::function<void(query::Context&, dia::StablePosition, base::StrID)> log_not_found
		):
			  error_position(error_position),
			  log_not_found(std::move(log_not_found)) {}
	};

	struct AdditionalLookupParameters final {
		bool with_wildcards = true;

		/**
		 * @brief Stop at the nearest scope level where the name is found, returning everything
		 * found on that level. When false, all the levels are searched, as for the overloads of a
		 * called function.
		 *
		 * @note A name and a call of the same name can find different symbols: with a local
		 * `let foo = 5;` and a global `fun foo()`, `foo` is the local, while `foo()` finds both,
		 * which is an invalid set of callables.
		 */
		bool stop_when_found = true;

		/**
		 * @brief The scope the lookup is written in.
		 *
		 * It decides which private and protected members of a class are visible.
		 */
		base::Optional<ScopeID> accessing_scope{};
	};

	/**
	 * @brief A class that can be used to create custom interfaces through inheritance.
	 */
	class CustomInterfaceABC {
	public:
		virtual ~CustomInterfaceABC() = default;

		/**
		 * @brief Perform a lookup in the custom interface.
		 * @param ctx The context to use for the lookup.
		 * @param name The name to look up.
		 * @param params Additional parameters for the lookup.
		 * @return The result of the lookup.
		 */
		virtual CRef<query::QResult<LookupResult>> lookup(
			query::Context& ctx, base::StrID name, AdditionalLookupParameters params
		) = 0;
	};

	/**
	 * HInterface is an abstraction over the lookup process.
	 * It is used to perform lookups in different contexts, and on different entities.
	 * @note All lookups should be performed through HInterface.
	 */
	class HInterface final {
		/**
		 * @brief The interface of the scope.
		 * It lookups from the set of all the symbols in the scope.
		 */
		struct ScopeInterface final {
			helios::ScopeID scope;
		};

		/**
		 * @brief The interface of the scope and all its parents.
		 * It lookups from the set of all the symbols in the scope and all the scopes parents.
		 */
		struct ScopeWithParentsInterface final {
			helios::ScopeID scope;
		};

		/**
		 * @brief Interface of a module.
		 */
		struct ModuleInterface final {
			helios::SymID id;
		};

		/**
		 * @brief Interface of a namespace.
		 */
		struct NamespaceInterface final {
			helios::SymID id;
		};

		/**
		 * @brief The interface of the type instance.
		 * The behavior depends on the type, but in general it
		 * represents what `symbol-of-given-type.abc` would do.
		 */
		struct TypeInstanceInterface final {
			tsh::AbstractType type;
		};

		/**
		 * @brief The interface of the type.
		 * The behavior depends on the type, but in general it
		 * represents what `given-type.abc` would do.
		 */
		struct TypeMetaInterface final {
			tsh::AbstractType type;
		};

		/**
		 * @brief A custom interface — anyone can create their own interface.
		 */
		struct CustomInterface final {
			Box<CustomInterfaceABC> custom;
		};

		using VariantT = std::variant<
			ScopeInterface,
			ScopeWithParentsInterface,
			ModuleInterface,
			NamespaceInterface,
			TypeInstanceInterface,
			TypeMetaInterface,
			CustomInterface>;

		VariantT data;

		explicit HInterface(VariantT data): data(std::move(data)) {}

	public:
		HInterface()                  = delete;
		HInterface(const HInterface&) = delete;
		HInterface(HInterface&&)      = default;

		HInterface& operator=(const HInterface&) = delete;
		HInterface& operator=(HInterface&&)      = default;

		/**
		 * Performs a lookup in a given interface.
		 */
		CRef<query::QResult<LookupResult>> lookup(
			query::Context& ctx, base::StrID name, AdditionalLookupParameters = {}
		) const;

		/**
		 * @brief Performs a lookup that has to find exactly one symbol.
		 * Reports diagnostic if no symbol was found.
		 *
		 * @return The path of the found symbol, owned by the cache of the lookup query.
		 */
		query::QResult<CRef<LookupPath>> lookupExpectSingle(
			const LookupErrorArgs& error_args,
			query::Context&        ctx,
			base::StrID            name,
			AdditionalLookupParameters = {}
		) const;

		/**
		 * @brief Performs a lookup that has to find at least one symbol.
		 *
		 * @return The result of the lookup, owned by the cache of the lookup query.
		 */
		query::QResult<CRef<LookupResult>> lookupExpectNonEmpty(
			const LookupErrorArgs& error_args,
			query::Context&        ctx,
			base::StrID            name,
			AdditionalLookupParameters = {}
		) const;

		/**
		 * @brief The symbol found by @ref lookupExpectSingle.
		 */
		query::QResult<SymID> lookupExpectSingleSym(
			const LookupErrorArgs& error_args,
			query::Context&        ctx,
			base::StrID            name,
			AdditionalLookupParameters = {}
		) const;

		/**
		 * @brief The interface of a symbol, i.e. what `sym.something` looks into.
		 *
		 * Namespace-like symbols (modules, namespaces) look into their own contents, a class looks
		 * into its statics (`MyClass.CONST`) and a symbol that holds a value looks into the members
		 * of its type (`my_var.field`).
		 *
		 * @note Fails, with a logged error, for symbol kinds that have no interface.
		 * @note Panics for `using`/`import` symbols, we should never lookup in them directly.
		 */
		static HInterface ofSymbol(query::Context& ctx, SymID symbol);

		static HInterface ofScope(const ScopeID scope) {
			return HInterface{ ScopeInterface{ scope } };
		}

		static HInterface ofScopeWithParents(const ScopeID scope) {
			return HInterface{ ScopeWithParentsInterface{ scope } };
		}

		static HInterface ofModule(SymID symbol) { return HInterface{ ModuleInterface{ symbol } }; }

		static HInterface ofNamespace(SymID symbol) {
			return HInterface{ NamespaceInterface{ symbol } };
		}

		static HInterface ofTypeInstance(const tsh::AbstractType type) {
			return HInterface{ TypeInstanceInterface{ type } };
		}

		static HInterface ofTypeMeta(const tsh::AbstractType type) {
			return HInterface{ TypeMetaInterface{ type } };
		}

		static HInterface ofCustom(Box<CustomInterfaceABC> custom) {
			return HInterface{ CustomInterface{ std::move(custom) } };
		}
	};

}
