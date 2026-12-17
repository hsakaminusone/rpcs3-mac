#include <gtest/gtest.h>

#include "util/types.hpp"
#include "Emu/system_config.h"
#include "Emu/Cell/SPUThread.h"

// The automatic SPU concurrency cap on Apple silicon.  Zero means no cap:
// reserving three performance cores for the PPU, RSX and main threads only
// leaves a useful limit once at least four spare cores remain.  The arithmetic
// must never underflow on a small performance-core count.
TEST(SpuConcurrency, AutoLimitTable)
{
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(0), 0u);
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(2), 0u);
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(3), 0u);
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(4), 0u);
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(6), 0u);
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(7), 4u);
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(10), 6u);
	EXPECT_EQ(spu::scheduler::auto_spu_concurrency_limit_for(12), 6u);
}
