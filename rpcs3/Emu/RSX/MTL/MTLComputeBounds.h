#pragma once

#include "util/types.hpp"

#include <limits>

// Host-side bounds for the Metal backend's internal compute dispatches.
//
// The GPU cannot preempt an internal compute kernel, so every dispatch shape is
// validated on the CPU before it is encoded: extents must be addressable by the
// kernel's u32 arithmetic, per-thread loops over a ratio of two validated
// extents are capped, and tile rounding must not wrap near the u32 limit.
// Nothing here touches Metal, so the contract is unit-tested without a device.
namespace mtl::compute
{
	// Largest per-thread loop count a kernel that walks a grid of regions may
	// run.  A packed-MSAA present mosaic or colour resolve derives its sample
	// grid from two texture extents; a grid past this bound is refused on the
	// host rather than encoded as an unbounded loop.
	inline constexpr u64 max_region_loops = 64;

	// A 2D dispatch extent needs non-zero axes and an area that fits the u32
	// thread-position domain the kernels use.
	constexpr bool valid_extent(u32 width, u32 height) noexcept
	{
		return width != 0 && height != 0 && static_cast<u64>(width) * height <= std::numeric_limits<u32>::max();
	}

	// Row-major byte and element offsets are formed in u32 arithmetic inside
	// the kernels (`y * stride + x`).  Check the pitch and plane span before
	// encoding them into a constant buffer, so a guest-derived width cannot
	// wrap the address arithmetic.  `stride_bytes` and `bytes_per_texel` are
	// bytes, not texels: a row must hold all of its texels.
	constexpr bool valid_plane(u32 width, u32 height, u32 stride_bytes, u32 bytes_per_texel) noexcept
	{
		const u64 row = static_cast<u64>(width) * bytes_per_texel;
		return width && height && bytes_per_texel && stride_bytes >= row &&
		       static_cast<u64>(stride_bytes) * (height - 1) + row <= std::numeric_limits<u32>::max();
	}

	// Per-element kernels run one invocation per element.  The count travels in
	// a u32 kernel parameter and in the grid, so it must stay inside that range.
	constexpr bool valid_element_count(u64 elements) noexcept
	{
		return elements != 0 && elements <= std::numeric_limits<u32>::max();
	}

	struct region_grid
	{
		u32 x;
		u32 y;
		bool valid;
	};

	// The sample grid of a packed mosaic over its multisampled image.  This
	// mirrors the kernel's `max(outer / inner, 1)` division and caps the product
	// at the host limit, so a kernel loop over the grid is bounded before it is
	// dispatched.
	constexpr region_grid region_grid_for(u32 outer_width, u32 outer_height, u32 inner_width, u32 inner_height) noexcept
	{
		if (!valid_extent(outer_width, outer_height) || !valid_extent(inner_width, inner_height))
		{
			return {0, 0, false};
		}

		const u32 x = outer_width / inner_width ? outer_width / inner_width : 1u;
		const u32 y = outer_height / inner_height ? outer_height / inner_height : 1u;

		if (static_cast<u64>(x) * y > max_region_loops)
		{
			return {x, y, false};
		}

		return {x, y, true};
	}

	// Rounded-up threadgroup count for a tiled dispatch.  Written with a
	// division and remainder instead of `extent + tile - 1` so an extent near
	// UINT32_MAX does not wrap to zero.
	constexpr u32 tile_group_count(u32 extent, u32 tile_extent) noexcept
	{
		return extent / tile_extent + ((extent % tile_extent) != 0 ? 1u : 0u);
	}

	// A span at `offset` of `size` bytes fits entirely inside `buffer_length`.
	constexpr bool span_fits(u64 buffer_length, u64 offset, u64 size) noexcept
	{
		return offset <= buffer_length && size <= buffer_length - offset;
	}
} // namespace mtl::compute
