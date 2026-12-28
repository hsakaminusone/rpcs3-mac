#pragma once

#include "MTLAvailability.h"

#ifdef RSX_ENABLE_METAL4

#include "MTLComputeBounds.h"

#include <vector>

namespace MTL
{
	class Device;
	class Fence;
	class Texture;
} // namespace MTL

namespace MTL4
{
	class Compiler;
}

namespace MTL4FX
{
	class SpatialScaler;
}

namespace mtl
{
	class command_recorder;
	class device;
	class resource_manager;

	// The pure half of the MetalFX spatial scaler path: the scaler key, the
	// enlargement gate and the cache bound.  Nothing here touches Metal, so the
	// checks that decide whether the pass runs and which scaler it reuses are
	// unit-tested without a device.
	namespace metalfx
	{
		// Enough for the current extent and one or two dynamic-resolution steps
		// without retaining a scaler per resolution the title ever visited.
		inline constexpr u32 max_cached_scalers = 8;

		struct scaler_key
		{
			u32 input_width = 0;
			u32 input_height = 0;
			u32 output_width = 0;
			u32 output_height = 0;
			u32 color_format = 0;
			u32 output_format = 0;

			friend constexpr bool operator==(const scaler_key&, const scaler_key&) = default;
		};

		constexpr scaler_key make_scaler_key(
			u32 input_width, u32 input_height, u32 output_width, u32 output_height, u32 color_format, u32 output_format) noexcept
		{
			return {input_width, input_height, output_width, output_height, color_format, output_format};
		}

		// MetalFX Spatial is an enlargement filter.  Both axes must grow; a
		// non-enlarging frame keeps the compose's own filter.
		constexpr bool is_enlargement(u32 input_width, u32 input_height, u32 width, u32 height) noexcept
		{
			return input_width < width && input_height < height;
		}

		// Everything the pass needs that is not a Metal object: a plain
		// single-sample 2D source, non-zero extents, and a content rectangle that
		// lies inside the input image.
		constexpr bool can_upscale(bool single_sample_2d, bool has_source, u32 input_width, u32 input_height, u32 input_content_width,
			u32 input_content_height, u32 output_width, u32 output_height) noexcept
		{
			return single_sample_2d && has_source && compute::valid_extent(input_width, input_height) && input_content_width &&
			       input_content_height && input_content_width <= input_width && input_content_height <= input_height &&
			       compute::valid_extent(output_width, output_height);
		}

		// A live resize and a dynamic-resolution title can offer a new extent
		// every frame.  Creating a scaler for each one would cycle through the
		// whole cache, so a scaler is used only after the input and output extent
		// have stayed the same for about this many frames.  Until then the
		// compose filter runs.  The key is the cached scaler key, which includes
		// the input extent: dynamic-resolution content inside a fixed input image
		// keeps the same scaler.
		inline constexpr u32 stable_frames_required = 10;

		class extent_stability
		{
		public:
			// Feed one frame's key.  Returns true once the key has matched for
			// stable_frames_required consecutive frames.
			bool observe(const scaler_key& key) noexcept
			{
				if (!m_has_key || !(m_key == key))
				{
					m_key = key;
					m_has_key = true;
					m_frames = 1;
					return false;
				}

				if (m_frames < stable_frames_required)
				{
					++m_frames;
				}

				return m_frames >= stable_frames_required;
			}

			void reset() noexcept
			{
				m_key = {};
				m_has_key = false;
				m_frames = 0;
			}

			u32 frames() const noexcept
			{
				return m_frames;
			}

		private:
			scaler_key m_key{};
			u32 m_frames = 0;
			bool m_has_key = false;
		};
	} // namespace metalfx

	// MetalFX spatial upscaling of the presented image, corresponding to the
	// `output_scaling = metalfx` mode.  Scalers are keyed by input/output extent
	// and pixel formats and created lazily through the Metal 4 compiler.
	class metalfx_spatial_pass
	{
	public:
		bool init(const device& dev, resource_manager& resources);
		void shutdown();

		// Encode one spatial upscale from `source` into an output image of
		// `width` x `height` and return it, or null when the pass cannot run and
		// the caller keeps its own filter.  `input_content_width/height` are the
		// guest rectangle inside the source image (dynamic resolution), while
		// the scaler's input extent is the source image's full size.  The
		// returned image belongs to this pass and stays valid until the next call
		// with a different size or format.
		MTL::Texture* run(
			command_recorder& recorder, MTL::Texture* source, u32 input_content_width, u32 input_content_height, u32 width, u32 height);

	private:
		struct scaler_entry
		{
			metalfx::scaler_key key{};
			MTL4FX::SpatialScaler* scaler = nullptr;
			MTL::Fence* fence = nullptr;
			u64 last_used = 0;
		};

		struct retired_scaler
		{
			MTL4FX::SpatialScaler* scaler = nullptr;
			MTL::Fence* fence = nullptr;
			u64 retire_serial = 0;
		};

		MTL4FX::SpatialScaler* acquire_scaler(u32 format, u32 input_width, u32 input_height, u32 output_width, u32 output_height);
		MTL::Texture* ensure_output(u32 format, u32 width, u32 height, u64 required_usage);
		void collect_retired();

		MTL::Device* m_device = nullptr;
		MTL4::Compiler* m_compiler = nullptr;
		resource_manager* m_resources = nullptr;
		bool m_supported = false;

		std::vector<scaler_entry> m_scalers;
		std::vector<retired_scaler> m_retired;
		u64 m_use_serial = 0;
		metalfx::extent_stability m_stability;

		MTL::Texture* m_output = nullptr;
		u32 m_output_format = 0;
		u32 m_output_width = 0;
		u32 m_output_height = 0;
		u64 m_output_usage = 0;
	};
} // namespace mtl

#endif // RSX_ENABLE_METAL4
