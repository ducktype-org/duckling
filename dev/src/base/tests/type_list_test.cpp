// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/comptime/type_list.hpp>

#include <tester/tester.hpp>

namespace {
	struct Incomplete;
}

class TypeListTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS TypeListTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(containsTest);
		TESTER_ADD_TEST(indexOfTest);
	}

	void containsTest() {
		using base::LIST_CONTAINS_V;
		using base::TypeList;

		static_assert(LIST_CONTAINS_V<int, TypeList<char, int, long>>);
		static_assert(!LIST_CONTAINS_V<short, TypeList<char, int, long>>);
		static_assert(!LIST_CONTAINS_V<int, TypeList<>>);
		// duplicates are fine, both when the type is there and when it is not
		static_assert(LIST_CONTAINS_V<int, TypeList<int, int>>);
		static_assert(!LIST_CONTAINS_V<long, TypeList<int, int>>);
		// cv-qualification is part of the type
		static_assert(!LIST_CONTAINS_V<const int, TypeList<int>>);
		// incomplete types never get instantiated
		static_assert(LIST_CONTAINS_V<Incomplete, TypeList<int, Incomplete>>);
	}

	void indexOfTest() {
		using base::LIST_INDEX_OF_V;
		using base::LIST_NPOS;
		using base::TypeList;

		static_assert(LIST_INDEX_OF_V<long, TypeList<char, int, long>> == 2);
		static_assert(LIST_INDEX_OF_V<short, TypeList<char, int, long>> == LIST_NPOS);
		static_assert(LIST_INDEX_OF_V<int, TypeList<>> == LIST_NPOS);
		// the FIRST occurrence
		static_assert(LIST_INDEX_OF_V<int, TypeList<char, int, int>> == 1);
	}
};

TESTER_COMMON_MAIN("/src/base/tests/");
