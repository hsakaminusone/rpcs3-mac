#pragma once

#include "Emu/RSX/gcm_enums.h"

#include <array>

namespace rsx
{
	// The guest channel names of one field of a packed guest word.
	enum class gcm_channel : u8
	{
		alpha = 0,
		red = 1,
		green = 2,
		blue = 3,
		padding = 4,
		stencil = 5,
		empty = 7,
	};

	// One channel field stored in a guest word.
	struct gcm_field
	{
		gcm_channel channel = gcm_channel::empty;
		u8 bits = 0;
	};

	// One guest texture format.  `gcm` is the CellGcmTexture value, `bpe` is the
	// block or texel size in bytes, and `swap_width` is the guest endian element
	// width.  `guest_argb_bits` holds up to four fields from the most significant
	// bits of the guest word to the least: bits 7:5 name the channel and bits 4:0
	// hold the width in bits (zero names a 32-bit field).  An unused field has
	// the channel `empty`.  Compressed block formats carry no channel fields.
	struct gcm_format_desc
	{
		u32 gcm = 0;
		u8 bpe = 0;
		u8 swap_width = 0;
		u32 guest_argb_bits = 0;
	};

	namespace detail
	{
		constexpr u8 gcm_field_bits(gcm_channel channel, u8 bits)
		{
			return static_cast<u8>((static_cast<u32>(channel) << 5) | (bits & 0x1Fu));
		}

		constexpr u32 gcm_fields(u8 first = 0xE0, u8 second = 0xE0, u8 third = 0xE0, u8 fourth = 0xE0)
		{
			return (static_cast<u32>(first) << 24) | (static_cast<u32>(second) << 16) |
			       (static_cast<u32>(third) << 8) | static_cast<u32>(fourth);
		}
	} // namespace detail

	// The guest byte-swap element width for a block or texel size.  A one-byte
	// surface needs no exchange; two- and eight-byte surfaces exchange 16-bit
	// words; four- and sixteen-byte surfaces exchange 32-bit words.
	constexpr u8 guest_swap_width(u32 bpe)
	{
		switch (bpe)
		{
		case 2:
		case 8: return 2;
		case 4:
		case 16: return 4;
		default: return 0;
		}
	}

	// Decode one guest field from `guest_argb_bits`; index zero is the field at
	// the most significant end of the guest word.
	constexpr gcm_field guest_argb_field(u32 guest_argb_bits, u8 index)
	{
		const u8 raw = static_cast<u8>((guest_argb_bits >> ((3u - index) * 8u)) & 0xFFu);
		const gcm_channel channel = static_cast<gcm_channel>(raw >> 5);

		if (channel == gcm_channel::empty)
		{
			return {};
		}

		const u8 low = raw & 0x1Fu;
		return { channel, static_cast<u8>(low == 0 ? 32 : low) };
	}

	inline constexpr std::array<gcm_format_desc, 27> gcm_format_descs = {{
		{ CELL_GCM_TEXTURE_B8, 1, 0, detail::gcm_fields(detail::gcm_field_bits(gcm_channel::blue, 8)) },
		{ CELL_GCM_TEXTURE_A1R5G5B5, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::alpha, 1), detail::gcm_field_bits(gcm_channel::red, 5),
			detail::gcm_field_bits(gcm_channel::green, 5), detail::gcm_field_bits(gcm_channel::blue, 5)) },
		{ CELL_GCM_TEXTURE_A4R4G4B4, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::alpha, 4), detail::gcm_field_bits(gcm_channel::red, 4),
			detail::gcm_field_bits(gcm_channel::green, 4), detail::gcm_field_bits(gcm_channel::blue, 4)) },
		{ CELL_GCM_TEXTURE_R5G6B5, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 5), detail::gcm_field_bits(gcm_channel::green, 6),
			detail::gcm_field_bits(gcm_channel::blue, 5)) },
		{ CELL_GCM_TEXTURE_A8R8G8B8, 4, 4, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::alpha, 8), detail::gcm_field_bits(gcm_channel::red, 8),
			detail::gcm_field_bits(gcm_channel::green, 8), detail::gcm_field_bits(gcm_channel::blue, 8)) },
		{ CELL_GCM_TEXTURE_COMPRESSED_DXT1, 8, 0, 0 },
		{ CELL_GCM_TEXTURE_COMPRESSED_DXT23, 16, 0, 0 },
		{ CELL_GCM_TEXTURE_COMPRESSED_DXT45, 16, 0, 0 },
		{ CELL_GCM_TEXTURE_G8B8, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::green, 8), detail::gcm_field_bits(gcm_channel::blue, 8)) },
		{ CELL_GCM_TEXTURE_COMPRESSED_B8R8_G8R8, 4, 0, 0 },
		{ CELL_GCM_TEXTURE_COMPRESSED_R8B8_R8G8, 4, 0, 0 },
		{ CELL_GCM_TEXTURE_R6G5B5, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 6), detail::gcm_field_bits(gcm_channel::green, 5),
			detail::gcm_field_bits(gcm_channel::blue, 5)) },
		{ CELL_GCM_TEXTURE_DEPTH24_D8, 4, 4, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 24), detail::gcm_field_bits(gcm_channel::stencil, 8)) },
		{ CELL_GCM_TEXTURE_DEPTH24_D8_FLOAT, 4, 4, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 24), detail::gcm_field_bits(gcm_channel::stencil, 8)) },
		{ CELL_GCM_TEXTURE_DEPTH16, 2, 2, detail::gcm_fields(detail::gcm_field_bits(gcm_channel::red, 16)) },
		{ CELL_GCM_TEXTURE_DEPTH16_FLOAT, 2, 2, detail::gcm_fields(detail::gcm_field_bits(gcm_channel::red, 16)) },
		{ CELL_GCM_TEXTURE_X16, 2, 2, detail::gcm_fields(detail::gcm_field_bits(gcm_channel::red, 16)) },
		{ CELL_GCM_TEXTURE_Y16_X16, 4, 4, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::green, 16), detail::gcm_field_bits(gcm_channel::red, 16)) },
		{ CELL_GCM_TEXTURE_R5G5B5A1, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 5), detail::gcm_field_bits(gcm_channel::green, 5),
			detail::gcm_field_bits(gcm_channel::blue, 5), detail::gcm_field_bits(gcm_channel::alpha, 1)) },
		{ CELL_GCM_TEXTURE_COMPRESSED_HILO8, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 8), detail::gcm_field_bits(gcm_channel::green, 8)) },
		{ CELL_GCM_TEXTURE_COMPRESSED_HILO_S8, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 8), detail::gcm_field_bits(gcm_channel::green, 8)) },
		{ CELL_GCM_TEXTURE_W16_Z16_Y16_X16_FLOAT, 8, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 16), detail::gcm_field_bits(gcm_channel::green, 16),
			detail::gcm_field_bits(gcm_channel::blue, 16), detail::gcm_field_bits(gcm_channel::alpha, 16)) },
		{ CELL_GCM_TEXTURE_W32_Z32_Y32_X32_FLOAT, 16, 4, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 32), detail::gcm_field_bits(gcm_channel::green, 32),
			detail::gcm_field_bits(gcm_channel::blue, 32), detail::gcm_field_bits(gcm_channel::alpha, 32)) },
		{ CELL_GCM_TEXTURE_X32_FLOAT, 4, 4, detail::gcm_fields(detail::gcm_field_bits(gcm_channel::red, 32)) },
		{ CELL_GCM_TEXTURE_D1R5G5B5, 2, 2, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::padding, 1), detail::gcm_field_bits(gcm_channel::red, 5),
			detail::gcm_field_bits(gcm_channel::green, 5), detail::gcm_field_bits(gcm_channel::blue, 5)) },
		{ CELL_GCM_TEXTURE_D8R8G8B8, 4, 4, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::padding, 8), detail::gcm_field_bits(gcm_channel::red, 8),
			detail::gcm_field_bits(gcm_channel::green, 8), detail::gcm_field_bits(gcm_channel::blue, 8)) },
		{ CELL_GCM_TEXTURE_Y16_X16_FLOAT, 4, 4, detail::gcm_fields(
			detail::gcm_field_bits(gcm_channel::red, 16), detail::gcm_field_bits(gcm_channel::green, 16)) },
	}};

	constexpr const gcm_format_desc* find_gcm_format_desc(u32 gcm)
	{
		for (const gcm_format_desc& desc : gcm_format_descs)
		{
			if (desc.gcm == gcm)
			{
				return &desc;
			}
		}

		return nullptr;
	}

	constexpr const gcm_format_desc& get_gcm_format_desc(u32 gcm)
	{
		if (const gcm_format_desc* desc = find_gcm_format_desc(gcm))
		{
			return *desc;
		}

		static constexpr gcm_format_desc fallback{};
		return fallback;
	}
} // namespace rsx
