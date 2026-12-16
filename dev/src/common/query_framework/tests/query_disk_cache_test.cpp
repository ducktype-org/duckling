// Copyright 2026 DuckType LLC
//
// This file is part of the Duckling project, licensed under the DuckType
// Compiler License, Version 1.0. See the LICENSE or LICENSE.md file in the root
// of this repository or https://ducktype.org/licenses/DTCL-1.0

#include <query_framework/entry/query_entry_point.hpp>
#include <query_framework/external/api.hpp>
#include <query_framework/input_query/query_input.hpp>
#include <query_framework/input_query/query_input_impl.hpp>
#include <query_framework/internal/context_access.hpp>
#include <query_framework/internal/query_graph/node_making.hpp>
#include <query_framework/internal/query_graph/query_graph.hpp>
#include <query_framework/internal/query_graph/query_state.hpp>
#include <query_framework/module_flags/module_flags.hpp>
#include <query_framework/query_int.hpp>
#include <query_framework/standard_query/query_impl.hpp>
#include <tester/tester.hpp>

#include <set>

// A side input the disk-cached query depends on, so it can be invalidated.
struct KeyOf_DiskSideInput {
	u64 v;

	KeyOf_DiskSideInput(u64 v): v(v) {}

	[[nodiscard]]
	query::QueryStableHash queryStablePerfectHash() const {
		return { v, 0, 0, 0 };
	}
};

DECLARE_QUERY_SIDE_INPUT(DiskSideInput, KeyOf_DiskSideInput);

// A stable-hashed query that is cached on disk. It uses an in-memory set as a stand-in for the
// on-disk artifact store so the test does not need the compiler's artifact collection.
struct KeyOf_Disk {
	u64 v;

	KeyOf_Disk(u64 v): v(v) {}

	[[nodiscard]]
	query::QueryStableHash queryStablePerfectHash() const {
		return { v, 0, 0, 0 };
	}
};

DECLARE_QUERY(
	DiskQuery,
	KeyOf_Disk,
	u64,
	({ .used_hashes             = query::UsedHashes::StableHash,
	   .can_be_loaded_from_disk = true,
	   .preserve_in_graph       = true,
	   .uses_qresult            = false })
);

// A regular (non-disk) query, used to check that its disk-erase hook is a safe no-op.
DECLARE_QUERY(PlainQuery, query::U64Key, u64, ({ .uses_qresult = false }));

struct IMPLEMENT_QUERY(DiskQuery, u64) {
	// Stand-in for the on-disk artifact store, keyed by the query's stable key hash.
	static inline std::set<base::Bit256> fake_disk;

	static auto provide(Context& ctx, QKey key) -> PResult {
		ctx.query<DiskSideInput>({ key.v });
		fake_disk.insert(key.queryStablePerfectHash());
		return key.v;
	}

	static auto loadFromDisk(const QKey& key) -> base::Optional<PResult> {
		if (fake_disk.contains(key.queryStablePerfectHash())) return PResult{ key.v };
		return {};
	}

	static auto deleteFromDisk(query::QueryStableHash hash) -> bool {
		return fake_disk.erase(hash) > 0;
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(DiskQuery);

struct IMPLEMENT_QUERY(PlainQuery, u64) {
	static auto provide([[maybe_unused]] Context& ctx, QKey key) -> PResult { return key.value; }

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(PlainQuery);

// A disk-cached query on a cycle with DiskCyclePartner. With an odd key it writes its artifact
// before it reaches the cycle.
DECLARE_QUERY(
	DiskCycleQuery,
	KeyOf_Disk,
	query::QResult<u64>,
	({ .used_hashes             = query::UsedHashes::StableHash,
	   .can_be_loaded_from_disk = true,
	   .preserve_in_graph       = true })
);

DECLARE_QUERY(DiskCyclePartner, query::U64Key, query::QResult<u64>, ({}));

struct IMPLEMENT_QUERY(DiskCycleQuery, query::QResult<u64>) {
	// Stand-in for the on-disk artifact store, keyed by the query's stable key hash.
	static inline std::set<base::Bit256> fake_disk;

	static auto provide(Context& ctx, QKey key) -> PResult {
		if (key.v % 2 == 1) fake_disk.insert(key.queryStablePerfectHash());
		return ctx.query<DiskCyclePartner>({ key.v });
	}

	static auto loadFromDisk(const QKey& key) -> base::Optional<PResult> {
		if (fake_disk.contains(key.queryStablePerfectHash())) return PResult{ key.v };
		return {};
	}

	static auto deleteFromDisk(query::QueryStableHash hash) -> bool {
		return fake_disk.erase(hash) > 0;
	}

	QUERY_AUTO_CACHE_COPY
};

struct IMPLEMENT_QUERY(DiskCyclePartner, query::QResult<u64>) {
	static auto provide(Context& ctx, QKey key) -> PResult {
		return ctx.query<DiskCycleQuery>({ key.value });
	}

	QUERY_AUTO_CACHE_COPY
};

QUERY_IMPLEMENTATION_BOILERPLATE(DiskCycleQuery);
QUERY_IMPLEMENTATION_BOILERPLATE(DiskCyclePartner);

IMPLEMENT_QUERY_SIDE_INPUT(DiskSideInput);

class DiskCacheCleanup: public tester::TestSuite {
#undef TESTER_CLASS
#define TESTER_CLASS DiskCacheCleanup

public:
	TESTER_TEST_SIMPLE_CONSTRUCTOR() {
		query::setTrackReverseGraph(true);
		TESTER_ADD_TEST(testDiskEraseWiring);
		TESTER_ADD_TEST(testInvalidationDeletesDiskCache);
		TESTER_ADD_TEST(testCycleDeletesDiskCache);
	}

private:
	/**
	 * @brief A disk-cached query that fails on a cycle removes its on-disk artifact, both the one
	 * left by an earlier compilation and the one it wrote itself before reaching the cycle.
	 */
	void testCycleDeletesDiskCache() {
		ImplementationOf_DiskCycleQuery::fake_disk.clear();

		// An artifact left by an earlier compilation, in which the query did not fail.
		const auto earlier_hash = KeyOf_Disk{ 10 }.queryStablePerfectHash();
		ImplementationOf_DiskCycleQuery::fake_disk.insert(earlier_hash);

		ASSERT_TRUE(query::entryPoint<DiskCycleQuery>({ 10 }).hasFailed());
		ASSERT_TRUE(not ImplementationOf_DiskCycleQuery::fake_disk.contains(earlier_hash));

		// The query writes its artifact itself and then reaches the cycle.
		const auto written_hash = KeyOf_Disk{ 11 }.queryStablePerfectHash();
		ASSERT_TRUE(query::entryPoint<DiskCycleQuery>({ 11 }).hasFailed());
		ASSERT_TRUE(not ImplementationOf_DiskCycleQuery::fake_disk.contains(written_hash));
	}

	/**
	 * @brief The disk-erase hook is wired for disk-cached queries and panics if wrongly invoked.
	 */
	void testDiskEraseWiring() {
		ImplementationOf_DiskQuery::fake_disk.clear();

		const auto hash = KeyOf_Disk{ 7 }.queryStablePerfectHash();
		ImplementationOf_DiskQuery::fake_disk.insert(hash);

		// DiskQuery's disk-erase hook deletes the on-disk artifact identified by the hash.
		ASSERT_TRUE(DiskQuery::QUERY_DATA.cache_data.disk_erase_function(hash));
		ASSERT_TRUE(not ImplementationOf_DiskQuery::fake_disk.contains(hash));

		// PlainQuery is not cached on disk. Its hook is never reached in real use (callers guard on
		// can_be_loaded_from_disk), so invoking it directly must panic rather than silently no-op.
		ASSERT_TRUE(not PlainQuery::QUERY_DATA.tags.can_be_loaded_from_disk);
		assertThrows<base::Panic>(
			[&] { PlainQuery::QUERY_DATA.cache_data.disk_erase_function(hash); },
			"PlainQuery disk-erase hook should panic when invoked"
		);
	}

	/**
	 * @brief Invalidating a disk-cached query removes its on-disk artifact.
	 */
	void testInvalidationDeletesDiskCache() {
		ImplementationOf_DiskQuery::fake_disk.clear();

		query::entryPoint<DiskQuery>({ 1 });

		const auto disk_hash = KeyOf_Disk{ 1 }.queryStablePerfectHash();
		ASSERT_TRUE(ImplementationOf_DiskQuery::fake_disk.contains(disk_hash));

		// No new inputs => invalidate everything, which removes DiskQuery(1) from the graph.
		query::external::invalidateQueries({});

		ASSERT_TRUE(not ImplementationOf_DiskQuery::fake_disk.contains(disk_hash));
	}
};

TESTER_COMMON_MAIN("/src/common/query_framework/tests/");
