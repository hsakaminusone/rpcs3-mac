#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLUpscaleMetalFX.h"

// The pure half of the MetalFX spatial upscale pass (MTLUpscaleMetalFX.h):
// the scaler cache key and the extent checks that decide whether the pass can
// run.  A wrong key would silently reuse a scaler with a different format or
// resolution, so equality is checked field by field.
#ifdef RSX_ENABLE_METAL4

TEST(MTLMetalFx, ScalerKeyEqualityCoversEveryField)
{
	const mtl::metalfx::scaler_key base = mtl::metalfx::make_scaler_key(1280, 720, 1920, 1080, 80, 80);

	EXPECT_EQ(base, base);
	EXPECT_EQ(base, mtl::metalfx::make_scaler_key(1280, 720, 1920, 1080, 80, 80));
	EXPECT_NE(base, mtl::metalfx::make_scaler_key(1281, 720, 1920, 1080, 80, 80));
	EXPECT_NE(base, mtl::metalfx::make_scaler_key(1280, 721, 1920, 1080, 80, 80));
	EXPECT_NE(base, mtl::metalfx::make_scaler_key(1280, 720, 1921, 1080, 80, 80));
	EXPECT_NE(base, mtl::metalfx::make_scaler_key(1280, 720, 1920, 1081, 80, 80));
	EXPECT_NE(base, mtl::metalfx::make_scaler_key(1280, 720, 1920, 1080, 81, 80));
	EXPECT_NE(base, mtl::metalfx::make_scaler_key(1280, 720, 1920, 1080, 80, 81));
}

TEST(MTLMetalFx, EnlargementRequiresBothAxesToGrow)
{
	EXPECT_TRUE(mtl::metalfx::is_enlargement(1280, 720, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::is_enlargement(1920, 1080, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::is_enlargement(1920, 720, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::is_enlargement(2560, 720, 1920, 1080));
}

TEST(MTLMetalFx, CanUpscaleValidatesSourceAndContentBounds)
{
	EXPECT_TRUE(mtl::metalfx::can_upscale(true, true, 1280, 720, 1280, 720, 1920, 1080));
	EXPECT_TRUE(mtl::metalfx::can_upscale(true, true, 1280, 720, 960, 540, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::can_upscale(false, true, 1280, 720, 1280, 720, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::can_upscale(true, false, 1280, 720, 1280, 720, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::can_upscale(true, true, 0, 720, 1280, 720, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::can_upscale(true, true, 1280, 720, 1281, 720, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::can_upscale(true, true, 1280, 720, 1280, 721, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::can_upscale(true, true, 1280, 720, 0, 720, 1920, 1080));
	EXPECT_FALSE(mtl::metalfx::can_upscale(true, true, 1280, 720, 1280, 720, 0, 1080));
}

TEST(MTLMetalFx, ScalerCacheIsBounded)
{
	EXPECT_GT(mtl::metalfx::max_cached_scalers, 0u);
	EXPECT_LE(mtl::metalfx::max_cached_scalers, 16u);
}

TEST(MTLMetalFx, ExtentStabilityWaitsForTenIdenticalFrames)
{
	const mtl::metalfx::scaler_key key = mtl::metalfx::make_scaler_key(1280, 720, 1920, 1080, 80, 80);
	mtl::metalfx::extent_stability stability;

	for (u32 frame = 0; frame + 1 < mtl::metalfx::stable_frames_required; ++frame)
	{
		EXPECT_FALSE(stability.observe(key)) << "frame " << frame;
	}

	EXPECT_TRUE(stability.observe(key));
	EXPECT_EQ(stability.frames(), mtl::metalfx::stable_frames_required);

	// A new extent starts the wait again.
	const mtl::metalfx::scaler_key moved = mtl::metalfx::make_scaler_key(1280, 720, 1920, 1081, 80, 80);
	EXPECT_FALSE(stability.observe(moved));
	EXPECT_EQ(stability.frames(), 1u);
	for (u32 frame = 1; frame + 1 < mtl::metalfx::stable_frames_required; ++frame)
	{
		EXPECT_FALSE(stability.observe(moved)) << "frame " << frame;
	}
	EXPECT_TRUE(stability.observe(moved));

	// Dynamic-resolution content moves inside the same input/output extent:
	// the scaler key, and therefore the stability gate, does not change.
	EXPECT_EQ(key, mtl::metalfx::make_scaler_key(1280, 720, 1920, 1080, 80, 80));
}

#endif // RSX_ENABLE_METAL4
