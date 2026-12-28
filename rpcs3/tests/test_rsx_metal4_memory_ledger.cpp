#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLMemoryLedger.h"

// The memory ledger: what the backend charged, and the one pressure policy.
//
// The bands are a pure function of the budget, so they are tested without a
// device: a caller that only has bytes must pick the same row the allocation
// sites do.

namespace
{
	struct ledger_fixture : ::testing::Test
	{
		void SetUp() override
		{
			mtl::memory_ledger::get().reset();
			mtl::memory_ledger::get().set_limits(1000, 0);
		}

		void TearDown() override
		{
			mtl::memory_ledger::get().reset();
		}
	};
}

TEST_F(ledger_fixture, budget_is_95_percent_of_the_recommendation)
{
	EXPECT_EQ(mtl::memory_ledger::get().recommended(), 1000u);
	EXPECT_EQ(mtl::memory_ledger::get().budget(), 950u);
}

TEST_F(ledger_fixture, bands_are_70_85_95_of_the_recommendation)
{
	const auto level = [](u64 bytes)
	{
		return mtl::memory_ledger::level_for(bytes);
	};

	EXPECT_EQ(level(0), mtl::pressure_level::normal);
	EXPECT_EQ(level(699), mtl::pressure_level::normal);
	EXPECT_EQ(level(700), mtl::pressure_level::trim);
	EXPECT_EQ(level(849), mtl::pressure_level::trim);
	EXPECT_EQ(level(850), mtl::pressure_level::reclaim);
	EXPECT_EQ(level(950), mtl::pressure_level::reclaim);
	EXPECT_EQ(level(951), mtl::pressure_level::refuse);

	// Refuse starts exactly where the budget ends, so level_for(bytes) == refuse
	// is the same condition as !can_allocate(bytes) when the driver total is
	// `bytes`.
	EXPECT_EQ(level(mtl::memory_ledger::get().budget() + 1), mtl::pressure_level::refuse);
}

TEST_F(ledger_fixture, bands_round_the_same_way_as_the_budget)
{
	mtl::memory_ledger::get().set_limits(199, 0);

	// 95% of 199 is 189.05, so the budget is 189; 190 must be refused.
	EXPECT_EQ(mtl::memory_ledger::get().budget(), 189u);
	EXPECT_EQ(mtl::memory_ledger::level_for(189), mtl::pressure_level::reclaim);
	EXPECT_EQ(mtl::memory_ledger::level_for(190), mtl::pressure_level::refuse);
	EXPECT_EQ(mtl::memory_ledger::level_for(199), mtl::pressure_level::refuse);
	EXPECT_EQ(mtl::memory_ledger::level_for(200), mtl::pressure_level::refuse);
}

TEST_F(ledger_fixture, severity_maps_the_bands_onto_the_shared_scale)
{
	EXPECT_EQ(mtl::memory_ledger::severity_for(mtl::pressure_level::normal), 0u);
	EXPECT_EQ(mtl::memory_ledger::severity_for(mtl::pressure_level::trim), 1u);
	EXPECT_EQ(mtl::memory_ledger::severity_for(mtl::pressure_level::reclaim), 2u);
	EXPECT_EQ(mtl::memory_ledger::severity_for(mtl::pressure_level::refuse), 3u);
}

TEST_F(ledger_fixture, charges_track_each_class_and_the_total)
{
	mtl::memory_ledger& ledger = mtl::memory_ledger::get();

	ledger.charge(mtl::mem_class::heap_private, 100);
	ledger.charge(mtl::mem_class::upload_ring, 40);
	ledger.charge(mtl::mem_class::upload_ring, 60);

	EXPECT_EQ(ledger.total(mtl::mem_class::heap_private), 100);
	EXPECT_EQ(ledger.total(mtl::mem_class::upload_ring), 100);
	EXPECT_EQ(ledger.total(mtl::mem_class::present), 0);
	EXPECT_EQ(mtl::mem_class_name(mtl::mem_class::stream_snapshot), "stream-snapshot");
	ledger.charge(mtl::mem_class::stream_snapshot, 120);
	EXPECT_EQ(ledger.total(mtl::mem_class::stream_snapshot), 120);
	ledger.charge(mtl::mem_class::stream_snapshot, -120);
	EXPECT_EQ(ledger.total(mtl::mem_class::stream_snapshot), 0);
	EXPECT_EQ(ledger.charged_total(), 200);

	// A release carries the same class as the charge.
	ledger.charge(mtl::mem_class::upload_ring, -60);
	EXPECT_EQ(ledger.total(mtl::mem_class::upload_ring), 40);
	EXPECT_EQ(ledger.charged_total(), 140);
}

TEST_F(ledger_fixture, live_level_uses_the_charged_total_until_a_sample)
{
	mtl::memory_ledger& ledger = mtl::memory_ledger::get();

	ledger.charge(mtl::mem_class::transient, 700);
	EXPECT_EQ(ledger.level(), mtl::pressure_level::trim);

	ledger.set_driver_total(100);
	EXPECT_EQ(ledger.level(), mtl::pressure_level::normal);
}

TEST_F(ledger_fixture, scratch_caps_shrink_with_pressure_bands)
{
	constexpr u64 base = 64u << 20;

	EXPECT_EQ(mtl::memory_ledger::cache_budget_for(base, mtl::pressure_level::normal), base);
	EXPECT_EQ(mtl::memory_ledger::cache_budget_for(base, mtl::pressure_level::trim), base / 2);
	EXPECT_EQ(mtl::memory_ledger::cache_budget_for(base, mtl::pressure_level::reclaim), base / 4);
	EXPECT_EQ(mtl::memory_ledger::cache_budget_for(base, mtl::pressure_level::refuse), 0u);
}

TEST_F(ledger_fixture, scratch_caps_follow_the_shared_severity_scale)
{
	constexpr u64 base = 32u << 20;

	EXPECT_EQ(mtl::memory_ledger::cache_budget_for_severity(base, 0), base);
	EXPECT_EQ(mtl::memory_ledger::cache_budget_for_severity(base, 1), base / 2);
	EXPECT_EQ(mtl::memory_ledger::cache_budget_for_severity(base, 2), base / 4);
	EXPECT_EQ(mtl::memory_ledger::cache_budget_for_severity(base, 3), 0u);
}
