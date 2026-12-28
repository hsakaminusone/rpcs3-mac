#include <gtest/gtest.h>

#include "Utilities/ppu_region_length.h"

TEST(PpuRegionLength, BucketsMatchTheConfiguredBoundaries)
{
	using namespace ppu_region_length;

	EXPECT_EQ(bucket_of(1), 0u);
	EXPECT_EQ(bucket_of(4), 0u);
	EXPECT_EQ(bucket_of(5), 1u);
	EXPECT_EQ(bucket_of(32), 3u);
	EXPECT_EQ(bucket_of(33), 4u);
	EXPECT_EQ(bucket_of(4096), bucket_count - 1u);
}

TEST(PpuRegionLength, NoteAccumulatesEventsAndInstructions)
{
	using namespace ppu_region_length;

	reset();
	EXPECT_TRUE(summary().empty());

	note(2);
	note(6);
	note(40);

	EXPECT_EQ(events().load(), 3u);
	EXPECT_EQ(instructions().load(), 48u);

	const std::string text = summary();
	EXPECT_NE(text.find("events 3"), std::string::npos);
	EXPECT_NE(text.find("instructions 48"), std::string::npos);
	// Only the 40-instruction block is at or above 32 instructions.
	EXPECT_NE(text.find("at least 32 instructions 83.3%"), std::string::npos);

	reset();
	EXPECT_TRUE(summary().empty());
}
