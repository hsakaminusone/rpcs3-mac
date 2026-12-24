#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLTextureCache.h"
#include "Emu/RSX/Common/TextureUtils.h"

// The guest's texture dimension is a contract with the shader, not an
// implementation detail: the guest's program declares the texture with a GLSL
// type (`texture1D`, `texture2D`, `texture3D`, `textureCube`), and Metal
// matches the bound resource against that declaration.
//
// A 1-D guest texture bound as a 2-D host texture is a type mismatch, the
// read returns undefined data, and the presenter blit -- the only draw in the
// frame that samples a 1-D texture -- replaces all three colour channels with
// it.  That is how the blit came to store black (handoff L230).  These tests
// ship with the release, so the mapping cannot regress unnoticed.
#ifdef RSX_ENABLE_METAL4

TEST(MTLTextureTypes, TheGuestDimensionMapsToTheHostTextureType)
{
	using dimension = rsx::texture_dimension_extended;

	EXPECT_EQ(MTL::TextureType1D, mtl::texture_cache::get_texture_type(dimension::texture_dimension_1d));
	EXPECT_EQ(MTL::TextureType2D, mtl::texture_cache::get_texture_type(dimension::texture_dimension_2d));
	EXPECT_EQ(MTL::TextureType3D, mtl::texture_cache::get_texture_type(dimension::texture_dimension_3d));
	EXPECT_EQ(MTL::TextureTypeCube, mtl::texture_cache::get_texture_type(dimension::texture_dimension_cubemap));
}

TEST(MTLTextureTypes, AOneDimensionalTextureHasExactlyOneRow)
{
	// The guest's height field carries no meaning for a 1-D texture, and Metal
	// rejects a 1-D texture with more than one row.
	const mtl::texture_extent extent = mtl::normalize_texture_extent(MTL::TextureType1D, 256, 7, 1, 1);
	EXPECT_EQ(256u, extent.width);
	EXPECT_EQ(1u, extent.height);
	EXPECT_EQ(1u, extent.depth);

	// The two-dimensional case is untouched: the height is the guest's.
	const mtl::texture_extent flat = mtl::normalize_texture_extent(MTL::TextureType2D, 256, 7, 1, 1);
	EXPECT_EQ(256u, flat.width);
	EXPECT_EQ(7u, flat.height);
}

TEST(MTLTextureTypes, MipLevelsHalveAndFloorAtOneTexel)
{
	// Level extents halve per level in each direction and never reach zero:
	// a level below one texel still stores one.
	const auto at = [](u32 level)
	{
		return mtl::get_texture_level_extent(MTL::TextureType2D, 64, 32, 1, level, 4, false);
	};

	EXPECT_EQ(at(0).width, 64u);
	EXPECT_EQ(at(1).width, 32u);
	EXPECT_EQ(at(3).width, 8u);
	EXPECT_EQ(at(6).width, 1u);
	EXPECT_EQ(at(9).width, 1u);
	EXPECT_EQ(at(1).height, 16u);
	EXPECT_EQ(at(5).height, 1u);

	// Row bytes track the level width, so bytesPerImage stays consistent.
	EXPECT_EQ(at(2).row_bytes, 16u * 4u);
	EXPECT_EQ(at(2).rows, 8u);
}

TEST(MTLTextureTypes, VolumeLevelsHalveInDepthButFlatLevelsDoNot)
{
	const auto volume = mtl::get_texture_level_extent(MTL::TextureType3D, 16, 16, 8, 2, 4, false);
	EXPECT_EQ(volume.depth, 2u);

	const auto flat = mtl::get_texture_level_extent(MTL::TextureType2D, 16, 16, 8, 2, 4, false);
	EXPECT_EQ(flat.depth, 1u);
}

TEST(MTLTextureTypes, CompressedLevelsRoundUpToWholeBlocks)
{
	// DXT levels are stored in whole 4x4 blocks: a 5x3 level is two blocks
	// wide and one block tall, never a partial block.
	const auto extent = mtl::get_texture_level_extent(MTL::TextureType2D, 5, 3, 1, 0, 8, true);
	EXPECT_EQ(extent.row_bytes, 2u * 8u);
	EXPECT_EQ(extent.rows, 1u);

	const auto tiny = mtl::get_texture_level_extent(MTL::TextureType2D, 1, 1, 1, 0, 8, true);
	EXPECT_EQ(tiny.row_bytes, 8u);
	EXPECT_EQ(tiny.rows, 1u);
}

TEST(MTLTextureTypes, TheDescriptorCarriesTheHostTextureType)
{
	// The descriptor is what the device sees, so the type has to survive the
	// construction: a 1-D descriptor with one row.
	MTL::TextureDescriptor* descriptor = mtl::texture_cache::make_descriptor(
		MTL::PixelFormat::PixelFormatBGRA8Unorm, MTL::TextureType1D, 256, 1, 1, 1);

	ASSERT_NE(nullptr, descriptor);
	EXPECT_EQ(MTL::TextureType1D, descriptor->textureType());
	EXPECT_EQ(256u, descriptor->width());
	EXPECT_EQ(1u, descriptor->height());
	descriptor->release();
}

TEST(MTLTextureTypes, UploadSpansCoverEveryMipFaceAndVolumeSlice)
{
	// The copy call takes one image per slice (`row_pitch * image_rows`) and a
	// whole-volume staging size (`row_pitch * rows`).  A 3-D texture advances the
	// source by one slice per call, so the two must not be conflated.
	const auto make_layout = [](u16 width_texel, u16 height_texel, u16 width_block, u16 height_block, u16 depth)
	{
		rsx::subresource_layout layout{};
		layout.width_in_texel = width_texel;
		layout.height_in_texel = height_texel;
		layout.width_in_block = width_block;
		layout.height_in_block = height_block;
		layout.depth = depth;
		return layout;
	};

	struct row
	{
		const char* name;
		rsx::subresource_layout layout;
		u32 block_size;
		bool expanded;
		u32 expected_row_pitch;
		u32 expected_image_rows;
		u32 expected_rows;
	};

	const row rows[] = {
		// A plain 2-D surface uses the guest block extent.
		{"2d", make_layout(13, 7, 13, 7, 1), 4, false, 13 * 4, 7, 7},
		// A narrow row is padded to the staging alignment.
		{"aligned-row", make_layout(3, 2, 3, 2, 1), 2, false, 8, 2, 2},
		// A cube face is one image; the face count does not change its span.
		{"cube-face", make_layout(8, 8, 8, 8, 1), 4, false, 32, 8, 8},
		// A one-texel mip still occupies one aligned row.
		{"mip-one-texel", make_layout(1, 1, 1, 1, 1), 4, false, 4, 1, 1},
		// A 3-D level carries every slice in its staging size, while one copy
		// image remains a single slice.
		{"volume", make_layout(4, 3, 4, 3, 5), 4, false, 16, 3, 15},
		// A compressed block row is the guest block row, not the expanded row.
		{"compressed-block", make_layout(8, 8, 2, 1, 1), 8, false, 16, 1, 1},
		// The expanded DXT decode writes BGRA texels, one per guest texel.
		{"expanded-blocks", make_layout(5, 3, 2, 1, 2), 8, true, 20, 3, 6},
	};

	for (const row& entry : rows)
	{
		SCOPED_TRACE(entry.name);
		const mtl::texture_upload_span span = mtl::get_texture_upload_span(entry.layout, entry.block_size, entry.expanded);
		EXPECT_EQ(entry.expected_row_pitch, span.row_pitch);
		EXPECT_EQ(entry.expected_image_rows, span.image_rows);
		EXPECT_EQ(entry.expected_rows, span.rows);
		EXPECT_EQ(span.row_pitch * span.rows, span.size);
		EXPECT_EQ(span.row_pitch * span.image_rows * entry.layout.depth, span.size);
	}
}

#endif // RSX_ENABLE_METAL4
