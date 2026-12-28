#include <gtest/gtest.h>

#include "Utilities/jit_region.h"

// C7-1: a hardened runtime allows one MAP_JIT region.  Every JIT user takes a
// block from the same reservation, and a released block is reused in place.
TEST(JitRegion, OneReservationForAllBlocks)
{
	EXPECT_TRUE(jit_region::base() != nullptr);
	EXPECT_GE(jit_region::reserved_bytes(), jit_region::runtime_bytes + jit_region::global_runtime_bytes);
	EXPECT_EQ(jit_region::reservation_count(), 1u);
}

TEST(JitRegion, ModuleBlocksComeFromTheOneRegionAndReuse)
{
	u8* const base = jit_region::base();
	ASSERT_NE(base, nullptr);

	u8* first = jit_region::reserve_block(jit_region::module_block_bytes);
	u8* second = jit_region::reserve_block(jit_region::module_block_bytes);
	ASSERT_NE(first, nullptr);
	ASSERT_NE(second, nullptr);
	EXPECT_NE(first, second);
	EXPECT_GE(first, base);
	EXPECT_LE(first + jit_region::module_block_bytes, base + jit_region::reserved_bytes());
	EXPECT_GE(second, base);
	EXPECT_LE(second + jit_region::module_block_bytes, base + jit_region::reserved_bytes());

	jit_region::release_block(first, jit_region::module_block_bytes);
	u8* reused = jit_region::reserve_block(jit_region::module_block_bytes);
	EXPECT_EQ(reused, first);

	EXPECT_EQ(jit_region::reservation_count(), 1u);

	jit_region::release_block(reused, jit_region::module_block_bytes);
	jit_region::release_block(second, jit_region::module_block_bytes);
}
