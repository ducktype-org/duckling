// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/module_tree/queries.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/all_class_elements.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <frontend/pst_parser/elements/hierarchy/statements/all_statements.hpp>
#include <helios/test_utils/helios_test_utils.hpp>
#include <helios_private/pst_layer/for_all.hpp>
#include <helios_private/pst_layer/macros.hpp>
#include <helios_private/pst_layer/stmts_from_aggregate.hpp>
#include <helios_private/symbols/symbols.hpp>

#include <base/config/build_type.hpp>
#include <base/except/exceptions.hpp>

#include <query_framework/entry/with_context_do.hpp>
#include <tester/tester.hpp>

using namespace compiler;
using namespace compiler::helios::test_utils;

class HeliosErrorsTests: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS HeliosErrorsTests

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(testPstForAll);
		TESTER_ADD_TEST(testGetStmtsFromStmtAggregate);
	}

private:
	void testPstForAll() {
		auto [module_id, root_scope] = getModule(fs::File(path("test_modules/pst_layer/for_all")));


		query::utils::withContextDo([&](query::Context& ctx) {
			auto module_file = ctx.query<compiler::frontend::QueryMainSourceFile>(module_id);
			auto pst         = getFilePST(ctx, module_file);

			auto root_element = pst->getRootElement().unlock(ctx);

			std::map<pst::ElementKind, u64> element_types_count;

			auto for_all_result
			    = compiler::helios::pstForAll(ctx, root_element, [&](const auto& element) {
					  element_types_count[element->getElementKind()]++;
				  });

			ASSERT_TRUE(for_all_result.status().isOk());

			ASSERT_EQUAL(element_types_count[pst::ElementKind::Namespace], 3);
			ASSERT_EQUAL(element_types_count[pst::ElementKind::Variable], 6);
			ASSERT_EQUAL(element_types_count[pst::ElementKind::Fun], 1);

			// Expands are transparent to pstForAll, so they shouldn't be counted as elements.
			ASSERT_EQUAL(element_types_count[pst::ElementKind::Expand], 0);
			// The same holds for the roots of their expansions.
			ASSERT_EQUAL(element_types_count[pst::ElementKind::ExpandRoot], 0);
			ASSERT_EQUAL(element_types_count[pst::ElementKind::TopLevel], 1);
		});

		// Same test, but with cutoff:
		query::utils::withContextDo([&](query::Context& ctx) {
			auto module_file = ctx.query<compiler::frontend::QueryMainSourceFile>(module_id);
			auto pst         = getFilePST(ctx, module_file);

			auto root_element = pst->getRootElement().unlock(ctx);

			std::map<pst::ElementKind, u64> element_types_count;

			auto cutoff = [&](const auto& element) {
				return element->getElementKind() == pst::ElementKind::Namespace;
			};

			auto for_all_result = compiler::helios::pstForAll(
				ctx,
				root_element,
				[&](const auto& element) { element_types_count[element->getElementKind()]++; },
				cutoff
			);

			ASSERT_TRUE(for_all_result.status().isOk());

			ASSERT_EQUAL(element_types_count[pst::ElementKind::Namespace], 0);
			ASSERT_EQUAL(element_types_count[pst::ElementKind::Variable], 0);
			ASSERT_EQUAL(element_types_count[pst::ElementKind::Fun], 1);

			// Expands are transparent to pstForAll, so they shouldn't be counted as elements.
			ASSERT_EQUAL(element_types_count[pst::ElementKind::Expand], 0);
		});
	}

	void testGetStmtsFromStmtAggregate() {
		auto [_, root_scope] = getModule(fs::File(path("test_modules/pst_layer/get_stmts")));

		auto n_namespace = getChain("N", root_scope).back();

		auto n_pst = compiler::helios::maybeSymbolPst(n_namespace)
		                 ->dynamicCast<pst::Namespace>()
		                 .illegalAccess()
		                 .value();

		auto n_body = n_pst->getBody().illegalAccess().value();

		query::utils::withContextDo([&](query::Context& ctx) {
			auto n_body_stmts = compiler::helios::getStmtsFromStmtAggregate(ctx, n_body);

			ASSERT_EQUAL(n_body_stmts.size(), 9);

			std::vector<std::string> expected_stmt_names
			    = { "a", "b", "c", "d", "e", "f", "g", "h", "N" };

			for (size_t i = 0; i < n_body_stmts.size(); i++) {
				auto stmt        = n_body_stmts.at(i);
				auto stmt_symbol = ctx.query<compiler::helios::QuerySymbolFromPST>(stmt);
				ASSERT_EQUAL(
					compiler::helios::name(stmt_symbol.valueOrPanic()),
					base::StrID(expected_stmt_names.at(i))
				);
			}

			// An expansion root is not a statement aggregate: its statements are only reached
			// through their expand, so passing the root itself panics.
			IF_BUILD_TYPE_DEV({
				auto first_expand = std::ranges::find_if(*n_body, [&](auto stmt) {
					return stmt.unlock(ctx)->getElementKind() == pst::ElementKind::Expand;
				});
				ASSERT_TRUE(first_expand != std::ranges::end(*n_body));

				auto expand    = (*first_expand).unlock(ctx).template dynamicCast<pst::Expand>();
				auto expansion = ctx.query<compiler::helios::QueryMacroExpansion>(expand.value())
				                     .valueOrPanic()
				                     .unlock(ctx);
				ASSERT_TRUE(!expansion->isStatementAggregate());

				try {
					compiler::helios::getStmtsFromStmtAggregate(ctx, expansion);
					fail("getStmtsFromStmtAggregate accepted an ExpandRoot.");
				} catch (const base::Panic&) {
					// expected
				}
			});
		});
	}
};

TESTER_COMMON_MAIN("/src/compiler/core/helios/tests/")
