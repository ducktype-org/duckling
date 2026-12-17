// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <base/memory/bytes.hpp>

#include <tester/tester.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <tuple>

namespace {
	struct Pair {
		std::uint16_t a;
		std::uint16_t b;
	};

	/** @brief The same object round-tripped through the constexpr branch. */
	constexpr Pair roundTrip(Pair p) {
		std::array<std::byte, sizeof(Pair)> buf{};
		base::storeObject<Pair>(buf, p);
		Pair out{};
		base::loadObject<Pair>(out, buf);
		return out;
	}

	constexpr bool copyAndFill() {
		std::array<std::byte, 4> src{
			std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 }, std::byte{ 4 }
		};
		std::array<std::byte, 6> dst{};
		base::fillBytes(dst, std::byte{ 9 });
		base::copyBytes(dst, src);
		return dst[0] == std::byte{ 1 } && dst[3] == std::byte{ 4 } && dst[4] == std::byte{ 9 }
		    && dst[5] == std::byte{ 9 };
	}
}

class BytesTest: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS BytesTest

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		TESTER_ADD_TEST(constexprTest);
		TESTER_ADD_TEST(runtimeTest);
		TESTER_ADD_TEST(alignUpTest);
	}

	void constexprTest() {
		static_assert(roundTrip({ .a = 1, .b = 2 }).a == 1);
		static_assert(roundTrip({ .a = 1, .b = 2 }).b == 2);
		static_assert(copyAndFill());
	}

	void runtimeTest() {
		const Pair                          p{ .a = 0x12'34, .b = 0xAB'CD };
		std::array<std::byte, sizeof(Pair)> buf{};
		base::storeObject<Pair>(buf, p);
		Pair out{};
		base::loadObject<Pair>(out, buf);
		ASSERT_EQUAL(p.a, out.a);
		ASSERT_EQUAL(p.b, out.b);

		ASSERT_TRUE(copyAndFill());

		// an empty source copies nothing and needs no room
		base::copyBytes(std::span<std::byte>{}, std::span<const std::byte>{});
		base::fillBytes(std::span<std::byte>{}, std::byte{ 0 });

		std::array<std::byte, 2> small{};
		std::array<std::byte, 3> big{};
		assertThrows<base::Panic>(
			[&] { base::copyBytes(small, big); }, "copyBytes into a smaller buffer did not panic"
		);
	}

	void alignUpTest() {
		static_assert(base::alignUp(0, 8) == 0);
		static_assert(base::alignUp(1, 8) == 8);
		static_assert(base::alignUp(8, 8) == 8);
		static_assert(base::alignUp(9, 4) == 12);
		static_assert(base::alignUp(5, 1) == 5);

		assertThrows<base::Panic>(
			[] { std::ignore = base::alignUp(4, 3); }, "a non-power-of-two alignment did not panic"
		);
		assertThrows<base::Panic>(
			[] { std::ignore = base::alignUp(std::numeric_limits<std::size_t>::max(), 8); },
			"an overflowing alignUp did not panic"
		);
	}
};

TESTER_COMMON_MAIN("/src/base/tests/");
