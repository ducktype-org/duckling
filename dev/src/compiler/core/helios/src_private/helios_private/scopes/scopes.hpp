// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

/**
 * @file scopes.hpp
 * @brief This file defines Queries responsible for creation of Scopes and operations on them.
 *
 * What are created for given PST element (list only for elements that have their own scope):
 * * TopLevel: Scope containing all top-level statements in the file.
 * * CodeBlockOrStmt: Scope containing all statements in the block.
 * * CodeBlock: Scope containing all statements in the block.
 *   Unless it is contained in CodeBlockOrStmt, then it does not have a scope.
 * * ClassBlock: Scope containing all statements in the class.
 * * If, While, For: Scope for symbols defined in the condition/iteration declaration.
 * * Fun, ClassMethod: Scope for function parameters.
 *
 * * ExprStmt: Scope for expresion lifetime
 *   (this will change in the future, we will just have scope for top-exprs).
 *
 * @note all symbols need a scope. If we don't have one, we should add it.
 */
#pragma once

#include <frontend/module_tree/module_id.hpp>
#include <frontend/pst_parser/elements/common/elements_list.hpp>
#include <frontend/pst_parser/elements/includes/basic.hpp>
#include <frontend/pst_parser/pst_query/generic_pst_query_key.hpp>
#include <helios/scope_id.hpp>
#include <helios_private/lookup/lookup_result.hpp>

#include <base/collections/optional.hpp>
#include <base/types/bit256.hpp>

#include <query_framework/query_int.hpp>
#include <string_id/string_id.hpp>

namespace compiler::helios {
	/**
	 * @brief Return all scopes currently stored by HELIOS.
	 * @note: This should be used for tests and debug only,
	 * and never in an actual query.
	 * @return std::vector<ScopeID>
	 */
	std::vector<ScopeID> getAllHeliosScopes();

	/**
	 * @brief Return parent scope or none for root-scopes.
	 */
	base::Optional<ScopeID> parent(ScopeID);

	/**
	 * @brief Return module the scope was defined in
	 */
	frontend::ModuleID module(ScopeID id);

	/**
	 * @brief Return depth of the scope in the scope tree.
	 */
	u64 scopeDepth(ScopeID);

	/**
	 * @brief Query root scope for given module.
	 * @todo: Right now RootScopes are empty, and in order to access proper module
	 * symbols, one need to get scope of root element of the main module file.
	 * This should be somehow refactored when multi-file modules will be introduced.
	 *
	 * \query_thread_safe_if_cache_and_struct
	 */
	DECLARE_QUERY(QueryRootScopeOf, frontend::ModuleID, ScopeID, ({ .uses_qresult = false }));

	/**
	 * @brief Generate HELIOS-scope associated with given PST element.
	 * Also: dictates what PST elements have their own scope.
	 *
	 * For some elements (e.g: code-block) this will be a scope of the element itself.
	 * For some it will be a scope this element is contained in (e.g. inner expression elements).
	 * For some (e.g: function) this might be slightly different.
	 * For some elements for which scope does not make sense, it can panic.
	 *
	 * @note Scope strucure are linked directly to PST structure.
	 * The reason for this is that handling scope structure without direct link to PST was highly
	 * bug prone and led to potential errors or lack of consistency between different fragments of
	 * code.
	 *
	 * \query_thread_safe_if_cache_and_struct
	 */
	DECLARE_QUERY(
		QueryPrimaryCodeScopeFor,
		pst::GenericPSTQueryKey<>,
		ScopeID,
		({
			.uses_qresult = false,
		})
	);

	/**
	 * @brief A helper function, to make scope API consistent.
	 * Generate scope of the body for given PST stmt element.
	 * Intuitively this is a scope, that you associate with given element,
	 * when looking at the code (think of namespaces for example).
	 */
	ScopeID queryBodyCodeScopeFor(query::Context&, pst::AccessLocked<pst::Stmt> stmt);

	struct KeyOf_LookupInScope final {
		ScopeID     scope;
		base::StrID name;
		bool        with_wildcards;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const;
	};

	/**
	 * @brief Symbols directly inside given scope that may provide the name: symbols of that name
	 * and `using`/`import` symbols whose selector provides it (wildcard ones only when
	 * `with_wildcards` is set). The `using`/`import` symbols are not resolved, they are returned
	 * as-is.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryLookupInScope, KeyOf_LookupInScope, CRef<query::QResult<std::vector<SymID>>>, ({})
	);

	struct KeyOf_LookupFromScope final {
		ScopeID     scope;
		base::StrID name;

		/**
		 * @brief Include the wildcard usings and imports (`using a.*`). Disabled for the lookup
		 * of the using target - the `a` in the example above - otherwise it would cycle.
		 */
		bool with_wildcards;

		/**
		 * @brief Continue the lookup in the enclosing scopes, the REPL history and the prelude.
		 */
		bool with_parents;

		[[nodiscard]]
		base::Bit256 queryUnstablePerfectHash() const;
	};

	/**
	 * @brief Performs lookup of single name starting from given scope.
	 *
	 * Each scope is searched together with everything its `using`/`import` symbols bring in,
	 * every scope is searched at most once, so recursive `using`/`import` are fine. The enclosing
	 * scopes are walked in a loop: the parent scopes, then the root scopes of the parent REPL
	 * modules and finally the implicit prelude, the symbols of the name are collected from all of
	 * them. The found `using`/`import` symbols are resolved, the result holds only the symbols they
	 * point at.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(
		QueryLookupFromScope, KeyOf_LookupFromScope, CRef<query::QResult<LookupResult>>, ({})
	);

	/**
	 * @brief Query all symbols that are directly inside given scope.
	 * Also: dictates what symbols are contained in what scopes.
	 *
	 * \query_thread_safe_if_cache
	 */
	DECLARE_QUERY(QuerySymbolsInScope, ScopeID, CRef<query::QResult<std::vector<SymID>>>, ({}));

	/**
	 * @brief The implicit `self` parameter of a method, or nothing for a `global` method.
	 *
	 * The only place that decides whether a method has a `self`: `QuerySymbolsInScope` puts it in
	 * the method's scope and `QueryDeclOfFun` makes it the first parameter, so the two agree.
	 */
	base::Optional<SymID> querySelfParameterOf(query::Context&, pst::Access<pst::Method> method);

	/**
	 * @brief The implicit `self` parameter of a destructor. A destructor always has one.
	 */
	SymID querySelfParameterOf(query::Context&, pst::Access<pst::Destructor> destructor);


	/**
	 * @brief Root scope of main module file.
	 * It is currently the "effective" root scope of a module.
	 * See: QueryRootScope for details
	 * @todo: this has to change in the future
	 *
	 * @param module
	 * @return ScopeID
	 */
	ScopeID queryRootScopeOfMainModuleFile(query::Context&, frontend::ModuleID module);

	/**
	 * @brief A way helios creates scope for given pst element.
	 */
	enum class ElementScopeKind {
		// Has standard scope:
		Standard,

		// Inherits scope from its parent:
		Transparent,

		// Gets parent scope of what transparent scope would be.
		// This is used for expand expressions, where the lookup should happen higher than the
		// expand statement itself.
		ParentTransparent,

		// Does not have a scope:
		Invalid,

		// In the future we might introduce:
		// * TransparentInvalid -- transparent for implementation, but invalid for user
		// this allows to easily implement scope parents, but disallow to get PrimaryScopes for
		// elements that don't have it.
		// For examples namespaces don't have primary scopes (which can be counterintuitive)
	};

	/**
	 * Determines scope kind for given PST element.
	 */
	ElementScopeKind getScopeKind(query::Context& ctx, pst::Access<pst::LangElement>);
}
