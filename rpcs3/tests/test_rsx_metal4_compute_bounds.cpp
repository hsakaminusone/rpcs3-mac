#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLAvailability.h"

#ifdef RSX_ENABLE_METAL4

#include "Emu/RSX/MTL/MTLComputeBounds.h"

#include <limits>

// The host-side bounds for the Metal backend's internal compute dispatches.
//
// Internal compute kernels cannot be preempted by the GPU watchdog, so every
// dispatch shape is validated before it is encoded.  These tests pin the pure
// contract: extents must be non-zero and addressable by u32 kernel arithmetic,
// loops over a sample grid are capped, tiled rounding cannot wrap, and planned
// spans must fit their backing resources.

TEST(MTLComputeBounds, ValidExtentRequiresNonZeroAndU32Area)
{
	EXPECT_TRUE(mtl::compute::valid_extent(1, 1));
	EXPECT_TRUE(mtl::compute::valid_extent(1920, 1080));
	EXPECT_TRUE(mtl::compute::valid_extent(65535, 65535));

	EXPECT_FALSE(mtl::compute::valid_extent(0, 1));
	EXPECT_FALSE(mtl::compute::valid_extent(1, 0));
	EXPECT_FALSE(mtl::compute::valid_extent(0, 0));

	// The kernel index domain is 32 bits, so an area past UINT32_MAX is refused
	// even when both extents are individually addressable.
	EXPECT_FALSE(mtl::compute::valid_extent(65536, 65536));
	EXPECT_TRUE(mtl::compute::valid_extent(std::numeric_limits<u32>::max(), 1));
	EXPECT_FALSE(mtl::compute::valid_extent(std::numeric_limits<u32>::max(), 2));
}

TEST(MTLComputeBounds, ValidPlaneChecksPitchAndByteSpan)
{
	EXPECT_TRUE(mtl::compute::valid_plane(1280, 720, 1280, 1));
	EXPECT_TRUE(mtl::compute::valid_plane(1280, 720, 1312, 1));

	// A pitch narrower than the row would wrap.
	EXPECT_FALSE(mtl::compute::valid_plane(1281, 720, 1280, 1));

	// A 4-byte texel needs a row of 4 * width bytes.  stride == width is a
	// texel count, not a valid byte pitch for this format.
	EXPECT_TRUE(mtl::compute::valid_plane(1280, 720, 5120, 4));
	EXPECT_FALSE(mtl::compute::valid_plane(1280, 720, 1280, 4));
	EXPECT_FALSE(mtl::compute::valid_plane(1280, 720, 5116, 4));

	// The row-major offset is formed in u32 inside the kernel.
	EXPECT_FALSE(mtl::compute::valid_plane(std::numeric_limits<u32>::max(), 2, std::numeric_limits<u32>::max(), 1));

	// Zero extents and a zero texel size have no valid plane.
	EXPECT_FALSE(mtl::compute::valid_plane(0, 720, 1280, 1));
	EXPECT_FALSE(mtl::compute::valid_plane(1280, 0, 1280, 1));
	EXPECT_FALSE(mtl::compute::valid_plane(1280, 720, 1280, 0));
}

TEST(MTLComputeBounds, ElementCountFitsTheKernelParameter)
{
	EXPECT_TRUE(mtl::compute::valid_element_count(1));
	EXPECT_TRUE(mtl::compute::valid_element_count(4097));
	EXPECT_TRUE(mtl::compute::valid_element_count(std::numeric_limits<u32>::max()));

	EXPECT_FALSE(mtl::compute::valid_element_count(0));
	EXPECT_FALSE(mtl::compute::valid_element_count(static_cast<u64>(std::numeric_limits<u32>::max()) + 1));
}

TEST(MTLComputeBounds, RegionGridFollowsTheKernelRatioAndCapsLoops)
{
	const auto grid = [](u32 ow, u32 oh, u32 iw, u32 ih) {
		return mtl::compute::region_grid_for(ow, oh, iw, ih);
	};

	// A 2x2 packed mosaic and a 4x4 one.
	const auto two = grid(2560, 1440, 1280, 720);
	EXPECT_TRUE(two.valid);
	EXPECT_EQ(two.x, 2u);
	EXPECT_EQ(two.y, 2u);

	const auto four = grid(5120, 2880, 1280, 720);
	EXPECT_TRUE(four.valid);
	EXPECT_EQ(four.x, 4u);
	EXPECT_EQ(four.y, 4u);

	// Equal or smaller outer extents clamp to one cell per axis, matching
	// `max(outer / inner, 1)` in the kernel.
	const auto equal = grid(1280, 720, 1280, 720);
	EXPECT_TRUE(equal.valid);
	EXPECT_EQ(equal.x, 1u);
	EXPECT_EQ(equal.y, 1u);

	const auto smaller = grid(640, 360, 1280, 720);
	EXPECT_TRUE(smaller.valid);
	EXPECT_EQ(smaller.x, 1u);
	EXPECT_EQ(smaller.y, 1u);

	// The product, not an individual axis, is the loop bound.
	const auto at_cap = grid(64, 1, 1, 1);
	EXPECT_TRUE(at_cap.valid);
	EXPECT_EQ(at_cap.x, 64u);
	EXPECT_EQ(at_cap.y, 1u);

	const auto past_cap = grid(65, 1, 1, 1);
	EXPECT_FALSE(past_cap.valid);
	EXPECT_EQ(past_cap.x, 65u);

	const auto product_past_cap = grid(18, 18, 2, 2);
	EXPECT_FALSE(product_past_cap.valid);
	EXPECT_EQ(product_past_cap.x, 9u);
	EXPECT_EQ(product_past_cap.y, 9u);

	// Zero extents decline rather than producing a division by zero or a
	// degenerate dispatch.
	EXPECT_FALSE(grid(0, 720, 1280, 720).valid);
	EXPECT_FALSE(grid(1280, 0, 1280, 720).valid);
	EXPECT_FALSE(grid(1280, 720, 0, 720).valid);
	EXPECT_FALSE(grid(1280, 720, 1280, 0).valid);
}

TEST(MTLComputeBounds, TileGroupCountDoesNotWrapNearU32Max)
{
	EXPECT_EQ(mtl::compute::tile_group_count(0, 16), 0u);
	EXPECT_EQ(mtl::compute::tile_group_count(1, 16), 1u);
	EXPECT_EQ(mtl::compute::tile_group_count(16, 16), 1u);
	EXPECT_EQ(mtl::compute::tile_group_count(17, 16), 2u);
	EXPECT_EQ(mtl::compute::tile_group_count(1920, 16), 120u);

	// Extents whose `extent + tile - 1` rounding would wrap.
	const u32 last_aligned = std::numeric_limits<u32>::max() - 15u;
	EXPECT_EQ(mtl::compute::tile_group_count(last_aligned, 16), last_aligned / 16u);
	EXPECT_EQ(mtl::compute::tile_group_count(last_aligned + 1u, 16), (last_aligned / 16u) + 1u);
	EXPECT_EQ(mtl::compute::tile_group_count(std::numeric_limits<u32>::max(), 16),
		(std::numeric_limits<u32>::max() / 16u) + 1u);
}

TEST(MTLComputeBounds, SpanFitsRejectsWraparoundAndOverrun)
{
	EXPECT_TRUE(mtl::compute::span_fits(1024, 0, 1024));
	EXPECT_TRUE(mtl::compute::span_fits(1024, 512, 512));
	EXPECT_TRUE(mtl::compute::span_fits(1024, 1024, 0));

	EXPECT_FALSE(mtl::compute::span_fits(1024, 0, 1025));
	EXPECT_FALSE(mtl::compute::span_fits(1024, 1025, 0));
	EXPECT_FALSE(mtl::compute::span_fits(1024, 1024, 1));

	// A guest-derived offset near the wrap point cannot turn into an in-bounds
	// span.
	EXPECT_FALSE(mtl::compute::span_fits(1024, std::numeric_limits<u64>::max() - 15u, 32));
}

#endif // RSX_ENABLE_METAL4
