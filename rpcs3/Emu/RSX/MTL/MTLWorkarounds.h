#pragma once

#include "util/types.hpp"

#ifdef RSX_ENABLE_METAL4

#include "Emu/system_config.h"

#include <array>

namespace mtl
{
	// Workarounds for driver limits and compiler bugs.  Each bit can be turned
	// off from the developer bitmask to A/B the workaround in a single run; the
	// default mask leaves every workaround active.
	enum class workaround : u32
	{
		depth_bounds_family_gate = 1u << 0,
		unknown_format_bgra8_fallback = 1u << 1,
		depth_pixel_format_view = 1u << 2,
		relaxed_math = 1u << 3,
		unaligned_index_copy = 1u << 4,
	};

	enum class gpu_family : u8
	{
		apple9_or_earlier,
		apple10_or_later,
	};

	struct workaround_platform
	{
		gpu_family family = gpu_family::apple9_or_earlier;
		// Zero means the OS version could not be read.
		u32 macos_major = 0;
	};

	struct workaround_entry
	{
		workaround id;
		const char* name;
		// Apple feedback report number, or zero when no report was filed.
		u32 feedback_number;
	};

	inline constexpr u32 no_feedback_number = 0;

	inline constexpr std::array<workaround_entry, 5> workaround_table{{
		{ workaround::depth_bounds_family_gate, "depth-bounds-family-gate", no_feedback_number },
		{ workaround::unknown_format_bgra8_fallback, "unknown-format-bgra8-fallback", no_feedback_number },
		{ workaround::depth_pixel_format_view, "depth-pixel-format-view", no_feedback_number },
		{ workaround::relaxed_math, "relaxed-math", no_feedback_number },
		{ workaround::unaligned_index_copy, "unaligned-index-copy", 23291220u },
	}};

	// Whether the platform still needs the workaround.  The native depth-bounds
	// setter exists from Apple10 onward; the other workarounds remain active on
	// every supported macOS version.
	inline constexpr bool workaround_applies(workaround id, const workaround_platform& platform)
	{
		switch (id)
		{
		case workaround::depth_bounds_family_gate:
			return platform.family != gpu_family::apple10_or_later;
		case workaround::relaxed_math:
		case workaround::unaligned_index_copy:
			return platform.macos_major == 0 || platform.macos_major >= 26;
		case workaround::unknown_format_bgra8_fallback:
		case workaround::depth_pixel_format_view:
		default:
			return true;
		}
	}

	inline constexpr bool workaround_enabled(workaround id, u32 disabled_mask)
	{
		return (disabled_mask & static_cast<u32>(id)) == 0;
	}

	inline bool workaround_enabled(workaround id)
	{
		return workaround_enabled(id, g_cfg.video.metal_disable_workarounds.get());
	}

	inline constexpr bool workaround_enabled(workaround id, const workaround_platform& platform, u32 disabled_mask)
	{
		return workaround_applies(id, platform) && workaround_enabled(id, disabled_mask);
	}

	inline bool workaround_enabled(workaround id, const workaround_platform& platform)
	{
		return workaround_enabled(id, platform, g_cfg.video.metal_disable_workarounds.get());
	}
}

#endif // RSX_ENABLE_METAL4
