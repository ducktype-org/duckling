// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <frontend/pst_parser/elements/hierarchy/actions/return.hpp>
#include <frontend/pst_parser/elements/hierarchy/class_elements/all_class_elements.hpp>
#include <frontend/pst_parser/elements/hierarchy/declarations/all_declarations.hpp>
#include <frontend/pst_parser/elements/hierarchy/not_statements/all_not_statements.hpp>
#include <frontend/pst_parser/pst/parsed_pst.hpp>
#include <frontend/pst_parser/test_utils/pst_test_utils.hpp>

#include <tester/tester.hpp>

#include <string_view>

/**
 * @brief Unlock groups (see pst::UnlockMode) and the accesses element getters give.
 */
class UnlockGroupsTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS UnlockGroupsTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(testFunctionBodyIsOneGroup);
		TESTER_ADD_TEST(testBodyEditKeepsSignatureGroup);
		TESTER_ADD_TEST(testStatementsOutsideBodiesStartGroups);
		TESTER_ADD_TEST(testFieldInitializerChangesFieldGroup);
		TESTER_ADD_TEST(testFieldOrderChangesFieldGroups);
		TESTER_ADD_TEST(testGlobalFunctionOrderKeepsGroups);
		TESTER_ADD_TEST(testGettersGiveSameGroupChildrenUnlocked);
		TESTER_ADD_TEST(testNestedBodyIsSeparateGroup);
		TESTER_ADD_TEST(testMacroExpansionIsGenerated);
	}

private:
	static constexpr std::string_view FUNCTION = R"(fun f(a: i64, b: i64) -> i64 = {
    var acc: i64 = a;
    while (acc < b) {
        if (acc % 2 == 0) {
            acc = acc + 3;
        }
        acc = acc + 1;
    }
    return acc;
}
)";

	static auto parse(std::string_view code) {
		return pst::ParsedPST<>::fromContents(code, pst::PSTType::Program);
	}

	template<typename T>
	static pst::Access<T> first(const auto& parsed) {
		return pst::viewAllSubTreeElementsFilter<T>(parsed->getRootElement())
		    .front()
		    .illegalAccess()
		    .value();
	}

	void testFunctionBodyIsOneGroup() {
		auto parsed = parse(FUNCTION);
		assertFalse(parsed->hasErrors(), "Unexpected parse error");

		auto fun  = first<pst::Fun>(parsed);
		auto body = fun->getBody().illegalAccess().value();
		assertTrue(
			body->getUnlockMode() == pst::UnlockMode::GroupRoot, "Function body is a group root"
		);
		assertTrue(
			fun->getUnlockGroupHash() != body->getUnlockGroupHash(),
			"Function body is a group of its own"
		);
		assertTrue(
			body->getUnlockGroupHash() == body->getHash(), "Group is identified by its root hash"
		);

		usize inside = 0;
		for (auto element:
		     pst::viewAllSubTreeElements(pst::AccessLocked<pst::CodeBlockOrStmt>(body))) {
			auto el = element.illegalAccess().value();
			if (&*el == &*body) continue;
			inside++;
			assertTrue(
				el->getUnlockMode() == pst::UnlockMode::GroupSubElement,
				"Statements, blocks and expressions inside a body are group sub elements: "
			        + el->elementType()
			);
			assertTrue(
				el->getUnlockGroupHash() == body->getUnlockGroupHash(),
				"Element inside a body belongs to the body group: " + el->elementType()
			);
		}
		assertTrue(inside > 10, "Body has elements");
	}

	void testBodyEditKeepsSignatureGroup() {
		auto before = parse(FUNCTION);
		auto edited = std::string(FUNCTION);
		edited.replace(edited.find("acc + 3"), 7, "acc + 4");
		auto after = parse(edited);

		auto fun_before = first<pst::Fun>(before);
		auto fun_after  = first<pst::Fun>(after);
		assertTrue(
			fun_before->getHash() == fun_after->getHash(),
			"Editing a body does not change the function statement group (its root hash)"
		);
		assertTrue(
			first<pst::Return>(before)->getHash() != first<pst::Return>(after)->getHash(),
			"Every element of a group is signed with it, so editing a body changes the hashes of "
			"all body elements"
		);
		assertTrue(
			fun_before->getBody().illegalAccess().value()->getUnlockGroupHash()
		        != fun_after->getBody().illegalAccess().value()->getUnlockGroupHash(),
			"Editing a body changes the body group"
		);
	}

	void testStatementsOutsideBodiesStartGroups() {
		auto parsed = parse("var g: i64 = 1 + 2;\n");
		assertFalse(parsed->hasErrors(), "Unexpected parse error");

		auto variable = first<pst::Variable>(parsed);
		auto value    = variable->getValue().value().illegalAccess().value();
		assertTrue(
			variable->getUnlockMode() == pst::UnlockMode::GroupRoot,
			"Global statement is a group root"
		);
		assertTrue(
			value->getUnlockMode() == pst::UnlockMode::GroupRoot,
			"Expression holder outside a body is a group root"
		);
		assertTrue(
			variable->getUnlockGroupHash() != value->getUnlockGroupHash(),
			"Expression holder outside a body starts its own group"
		);
	}

	void testFieldInitializerChangesFieldGroup() {
		auto without = parse("class P {\n    x: i64;\n}\n");
		auto with    = parse("class P {\n    x: i64 = 1;\n}\n");
		assertFalse(without->hasErrors() || with->hasErrors(), "Unexpected parse error");

		assertTrue(
			first<pst::Field>(without)->getUnlockGroupHash()
		        != first<pst::Field>(with)->getUnlockGroupHash(),
			"Adding a field initializer changes the field group"
		);
	}

	void testFieldOrderChangesFieldGroups() {
		auto before = parse("class P {\n    x: i64;\n    y: i64;\n}\n");
		auto after  = parse("class P {\n    y: i64;\n    x: i64;\n}\n");
		assertFalse(before->hasErrors() || after->hasErrors(), "Unexpected parse error");

		auto fields_before
		    = pst::viewAllSubTreeElementsFilter<pst::Field>(before->getRootElement());
		auto fields_after = pst::viewAllSubTreeElementsFilter<pst::Field>(after->getRootElement());
		assertTrue(fields_before.size() == 2 && fields_after.size() == 2, "Two fields");
		assertTrue(
			fields_before[0].illegalAccess().value()->getUnlockGroupHash()
		        != fields_after[1].illegalAccess().value()->getUnlockGroupHash(),
			"A class body is ordered, so moving field `x` changes its group"
		);
	}

	void testGlobalFunctionOrderKeepsGroups() {
		auto before = parse("fun f() -> i64 = 1;\nfun g() -> i64 = 2;\n");
		auto after  = parse("fun g() -> i64 = 2;\nfun f() -> i64 = 1;\n");
		assertFalse(before->hasErrors() || after->hasErrors(), "Unexpected parse error");

		assertTrue(
			before->getRootElement().illegalAccess().value()->getUnlockGroupHash()
		        == after->getRootElement().illegalAccess().value()->getUnlockGroupHash(),
			"The top level is unordered, so swapping two functions keeps its group"
		);
		auto funs_before = pst::viewAllSubTreeElementsFilter<pst::Fun>(before->getRootElement());
		auto funs_after  = pst::viewAllSubTreeElementsFilter<pst::Fun>(after->getRootElement());
		assertTrue(funs_before.size() == 2 && funs_after.size() == 2, "Two functions");
		assertTrue(
			funs_before[0].illegalAccess().value()->getUnlockGroupHash()
		        == funs_after[1].illegalAccess().value()->getUnlockGroupHash(),
			"Swapping two global functions keeps the group of each function"
		);
	}

	void testGettersGiveSameGroupChildrenUnlocked() {
		auto parsed = parse(FUNCTION);

		auto fun = first<pst::Fun>(parsed);
		assertTrue(
			fun->getName().getIfUnlocked().has_value(), "Function name is in the function group"
		);
		assertFalse(fun->getBody().getIfUnlocked().has_value(), "Function body starts a new group");

		auto variable = first<pst::Variable>(parsed);
		assertTrue(
			variable->getValue().value().getIfUnlocked().has_value(),
			"Variable value inside a body is in the body group"
		);
		assertFalse(
			variable->getValue().value().asLocked().illegalAccess().value()->getUnlockMode()
		        == pst::UnlockMode::GroupRoot,
			"Variable value inside a body is a group sub element"
		);
	}

	void testNestedBodyIsSeparateGroup() {
		auto parsed = parse(R"(fun outer() -> i64 = {
    fun inner() -> i64 = {
        return 1;
    }
    return inner();
}
)");
		assertFalse(parsed->hasErrors(), "Unexpected parse error");

		auto funs = pst::viewAllSubTreeElementsFilter<pst::Fun>(parsed->getRootElement());
		assertTrue(funs.size() == 2, "Two functions");
		auto outer_body = funs[0].illegalAccess().value()->getBody().illegalAccess().value();
		auto inner      = funs[1].illegalAccess().value();
		auto inner_body = inner->getBody().illegalAccess().value();

		assertTrue(
			inner->getUnlockMode() == pst::UnlockMode::GroupSubElement,
			"Nested function statement is in the outer body group"
		);
		assertTrue(
			inner_body->getUnlockMode() == pst::UnlockMode::GroupRoot,
			"A single group scope opened inside another one starts a new group"
		);
		assertTrue(
			inner_body->getUnlockGroupHash() != outer_body->getUnlockGroupHash(),
			"Nested body is a group of its own"
		);
	}

	void testMacroExpansionIsGenerated() {
		const auto expand = [](std::string_view code) {
			return pst::ParsedPST<>::fromExpand(
				dia::StablePosition::fakePosition(),
				code,
				pst::LangParserContext::programBaseContext()
			);
		};
		auto parsed = expand(FUNCTION);
		assertFalse(parsed->hasErrors(), "Unexpected parse error");

		for (auto element: pst::viewAllSubTreeElements(parsed->getRootElement())) {
			auto el = element.illegalAccess().value();
			assertTrue(el->isGenerated(), "Expanded code is generated: " + el->elementType());
		}
		assertFalse(
			first<pst::Fun>(parse(FUNCTION))->isGenerated(), "Source file code is not generated"
		);

		auto fun = first<pst::Fun>(parsed);
		assertTrue(
			fun->getBody().getIfUnlocked().has_value(),
			"Generated elements are not inputs, so getters give all of them unlocked"
		);

		auto edited = std::string(FUNCTION);
		edited.replace(edited.find("acc + 3"), 7, "acc + 4");
		assertTrue(
			fun->getHash() != first<pst::Fun>(expand(edited))->getHash(),
			"All hashes are signed with the whole expansion, so queries keyed by them depend on it"
		);
	}

public:
	~UnlockGroupsTest() override = default;
};

TESTER_COMMON_MAIN("/src/compiler/core/frontend/pst_parser/tests/");
