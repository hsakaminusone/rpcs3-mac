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
	EXPECT_EQ(mtl::memory_ledger::get().budget(), 950u);
}

TEST_F(ledger_fixture, bands_are_70_85_95)
{
	const auto level = [](u64 bytes)
	{
		return mtl::memory_ledger::level_for(bytes);
	};

	EXPECT_EQ(level(0), mtl::pressure_level::normal);
	EXPECT_EQ(level(664), mtl::pressure_level::normal);
	EXPECT_EQ(level(665), mtl::pressure_level::trim);
	EXPECT_EQ(level(807), mtl::pressure_level::trim);
	EXPECT_EQ(level(808), mtl::pressure_level::reclaim);
	EXPECT_EQ(level(902), mtl::pressure_level::reclaim);
	EXPECT_EQ(level(903), mtl::pressure_level::refuse);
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
