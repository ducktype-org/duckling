// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/comptime/aggregate_arity.hpp>

#include <tester/tester.hpp>

#include <mutex>
#include <string>
#include <vector>

namespace {
	struct Three {
		int         a;
		double      b;
		std::string c;
	};

	struct Empty {};

	struct Base {};

	struct Derived: Base {
		int a;
	};

	struct WithArray {
		int a;
		// NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays)
		char tag[4];
	};

	/** @brief A reference member between two arrays - it used to stop the scan at 5. */
	struct WithArrayAndReference {
		int a{};
		// NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays)
		char tag[4]{};
		int& b = a;
		// NOLINTNEXTLINE(cppcoreguidelines-avoid-c-arrays,modernize-avoid-c-arrays)
		char tag2[4]{};
	};

	struct NoMove {
		NoMove()                         = default;
		NoMove(const NoMove&)            = delete;
		NoMove(NoMove&&)                 = delete;
		NoMove& operator=(const NoMove&) = delete;
		NoMove& operator=(NoMove&&)      = delete;
		~NoMove()                        = default;
	};

	struct WithNoMove {
		int    a;
		NoMove m;
		int    b;
	};

	struct WithMutex {
		std::mutex m;
		int        b;
	};

	struct WithReferences {
		int        a;
		int&       r;
		const int& cr;
		int        b;
	};

	struct WithRvalueReference {
		int&& r;
		int   x;
	};

	/** @brief No default constructor, so it cannot be value-initialized from `{}`. */
	struct NoDefault {
		explicit(false) NoDefault(int) {}
	};

	struct DerivedNoDefault: Base {
		NoDefault n;
	};

	struct DerivedNoDefaultSecond: Base {
		int       a;
		NoDefault n;
	};

	struct DerivedReference: Base {
		int& r;
	};

	struct NoMoveBase: NoMove {
		int a;
	};

	struct DerivedEmpty: Base {};

	struct Plain {
		int x;
	};

	/** @brief The first MEMBER is of class type - that is not a base. */
	struct FirstMemberIsClass {
		Plain p;
		int   a;
	};
}

class AggregateArityTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS AggregateArityTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(basicTest);
		TESTER_ADD_TEST(unmovableAndReferenceTest);
		TESTER_ADD_TEST(hasBaseTest);
	}

	void basicTest() {
		static_assert(base::ELIDED_ARITY_V<Three> == 3);
		static_assert(base::ELIDED_ARITY_V<Empty> == 0);
		// a C array field takes one clause per element
		static_assert(base::ELIDED_ARITY_V<WithArray> == 5);
		static_assert(base::ELIDED_ARITY_V<std::vector<int>> == base::LADDER_MAX + 1);

		static_assert(base::ACCEPTS_ANY_LENGTH_V<std::vector<int>>);
		static_assert(!base::ACCEPTS_ANY_LENGTH_V<Three>);

		static_assert(base::HAS_BASE_V<Derived>);
		static_assert(!base::HAS_BASE_V<Three>);
	}

	void unmovableAndReferenceTest() {
		// a member with no copy or move is still initialized from the prvalue operator
		static_assert(base::ELIDED_ARITY_V<WithNoMove> == 3);
		static_assert(base::ELIDED_ARITY_V<WithMutex> == 2);
		// references of every kind are reached, so the count does not stop at them
		static_assert(base::ELIDED_ARITY_V<WithReferences> == 4);
		static_assert(base::ELIDED_ARITY_V<WithRvalueReference> == 2);
		// 1 + 4 + 1 + 4 - the arrays still count per element
		static_assert(base::ELIDED_ARITY_V<WithArrayAndReference> == 10);
	}

	void hasBaseTest() {
		// a later member that cannot be value-initialized must not hide the base
		static_assert(base::HAS_BASE_V<DerivedNoDefault>);
		static_assert(base::HAS_BASE_V<DerivedNoDefaultSecond>);
		static_assert(base::HAS_BASE_V<DerivedReference>);
		static_assert(base::HAS_BASE_V<NoMoveBase>);
		static_assert(base::HAS_BASE_V<DerivedEmpty>);

		static_assert(!base::HAS_BASE_V<FirstMemberIsClass>);
		static_assert(!base::HAS_BASE_V<Empty>);
	}
};

TESTER_COMMON_MAIN("/src/base/tests/");
