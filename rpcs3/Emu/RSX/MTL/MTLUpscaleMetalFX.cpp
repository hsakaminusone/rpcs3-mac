#include "MTLDevice.h"
#include "MTLUpscaleMetalFX.h"

#ifdef RSX_ENABLE_METAL4

#include "MTLCommandRecorder.h"
#include "MTLResourceManager.h"

#include "MetalFX/MetalFX.hpp"

#include "util/logs.hpp"

#include <algorithm>

namespace mtl
{
	namespace
	{
		// The Metal 4 scaler takes 8-bit perceptual input/output.  Packed colour
		// formats widen to BGRA8/RGBA8 on the host, and an sRGB snapshot matches
		// the same perceptual space.  HDR float formats keep the compose filter.
		bool is_supported_format(MTL::PixelFormat format)
		{
			switch (format)
			{
			case MTL::PixelFormat::PixelFormatBGRA8Unorm:
			case MTL::PixelFormat::PixelFormatBGRA8Unorm_sRGB:
			case MTL::PixelFormat::PixelFormatRGBA8Unorm:
			case MTL::PixelFormat::PixelFormatRGBA8Unorm_sRGB: return true;
			default: return false;
			}
		}
	} // namespace

	bool metalfx_spatial_pass::init(const device& dev, resource_manager& resources)
	{
		m_device = dev.dev();
		m_compiler = dev.fixed_compiler();
		m_resources = &resources;
		m_supported = false;

		if (!m_device || !m_compiler)
		{
			return false;
		}

		m_supported =
			MTLFX::SpatialScalerDescriptor::supportsDevice(m_device) && MTLFX::SpatialScalerDescriptor::supportsMetal4FX(m_device);
		return m_supported;
	}

	void metalfx_spatial_pass::shutdown()
	{
		m_stability.reset();
		for (scaler_entry& entry : m_scalers)
		{
			if (entry.scaler)
			{
				entry.scaler->setColorTexture(nullptr);
				entry.scaler->setOutputTexture(nullptr);
				entry.scaler->setFence(nullptr);
				entry.scaler->release();
			}

			if (entry.fence)
			{
				entry.fence->release();
			}
		}

		m_scalers.clear();

		for (retired_scaler& entry : m_retired)
		{
			if (entry.scaler)
			{
				entry.scaler->setColorTexture(nullptr);
				entry.scaler->setOutputTexture(nullptr);
				entry.scaler->setFence(nullptr);
				entry.scaler->release();
			}

			if (entry.fence)
			{
				entry.fence->release();
			}
		}

		m_retired.clear();

		if (m_output)
		{
			if (m_resources)
			{
				m_resources->defer_release(m_output);
			}
			else
			{
				m_output->release();
			}

			m_output = nullptr;
		}

		m_output_format = 0;
		m_output_width = 0;
		m_output_height = 0;
		m_output_usage = 0;
		m_use_serial = 0;
		m_supported = false;
		m_device = nullptr;
		m_compiler = nullptr;
		m_resources = nullptr;
	}

	void metalfx_spatial_pass::collect_retired()
	{
		for (auto it = m_retired.begin(); it != m_retired.end();)
		{
			if (m_use_serial < it->retire_serial)
			{
				++it;
				continue;
			}

			if (it->scaler)
			{
				it->scaler->setColorTexture(nullptr);
				it->scaler->setOutputTexture(nullptr);
				it->scaler->setFence(nullptr);
				it->scaler->release();
			}

			if (it->fence)
			{
				it->fence->release();
			}

			it = m_retired.erase(it);
		}
	}

	MTL4FX::SpatialScaler* metalfx_spatial_pass::acquire_scaler(
		u32 format, u32 input_width, u32 input_height, u32 output_width, u32 output_height)
	{
		const metalfx::scaler_key key = metalfx::make_scaler_key(input_width, input_height, output_width, output_height, format, format);

		for (scaler_entry& entry : m_scalers)
		{
			if (entry.key == key)
			{
				entry.last_used = m_use_serial;
				return entry.scaler;
			}
		}

		if (m_scalers.size() >= metalfx::max_cached_scalers)
		{
			auto victim = std::min_element(m_scalers.begin(), m_scalers.end(),
				[](const scaler_entry& lhs, const scaler_entry& rhs)
				{
					return lhs.last_used < rhs.last_used;
				});

			if (victim != m_scalers.end())
			{
				// The scaler may still be named by a commit in the present ring.
				// Retiring it for a few uses keeps those commits valid while the
				// bounded cache keeps replacing least-recently-used entries.
				m_retired.push_back({victim->scaler, victim->fence, m_use_serial + frame_slot_count + 2});
				m_scalers.erase(victim);
			}
		}

		const MTL::PixelFormat pixel_format = static_cast<MTL::PixelFormat>(format);
		NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();

		MTLFX::SpatialScalerDescriptor* descriptor = MTLFX::SpatialScalerDescriptor::alloc()->init();
		descriptor->setColorTextureFormat(pixel_format);
		descriptor->setOutputTextureFormat(pixel_format);
		descriptor->setInputWidth(input_width);
		descriptor->setInputHeight(input_height);
		descriptor->setOutputWidth(output_width);
		descriptor->setOutputHeight(output_height);
		descriptor->setColorProcessingMode(MTLFX::SpatialScalerColorProcessingModePerceptual);

		MTL4FX::SpatialScaler* scaler = descriptor->newSpatialScaler(m_device, m_compiler);
		descriptor->release();
		pool->release();

		if (!scaler)
		{
			return nullptr;
		}

		MTL::Fence* fence = m_device->newFence();
		if (!fence)
		{
			scaler->release();
			return nullptr;
		}

		// Metal 4 command buffers do not track resources; the scaler's fence is
		// the application-side ordering aid for its internal passes.
		scaler->setFence(fence);
		m_scalers.push_back({key, scaler, fence, m_use_serial});
		return scaler;
	}

	MTL::Texture* metalfx_spatial_pass::ensure_output(u32 format, u32 width, u32 height, u64 required_usage)
	{
		if (m_output && m_output_format == format && m_output_width == width && m_output_height == height &&
			m_output_usage == required_usage)
		{
			return m_output;
		}

		if (m_output)
		{
			m_resources->defer_release(m_output);
			m_output = nullptr;
		}

		const MTL::PixelFormat pixel_format = static_cast<MTL::PixelFormat>(format);
		MTL::TextureDescriptor* descriptor = MTL::TextureDescriptor::texture2DDescriptor(pixel_format, width, height, false);
		descriptor->setUsage(static_cast<MTL::TextureUsage>(required_usage) | MTL::TextureUsageShaderRead);
		m_output = m_resources->new_texture(descriptor, MTL::StorageModePrivate, mem_class::present);
		descriptor->release();

		if (!m_output)
		{
			m_output_format = 0;
			m_output_width = 0;
			m_output_height = 0;
			m_output_usage = 0;
			return nullptr;
		}

		m_resources->make_persistent(m_output);
		m_output_format = format;
		m_output_width = width;
		m_output_height = height;
		m_output_usage = required_usage;
		return m_output;
	}

	MTL::Texture* metalfx_spatial_pass::run(
		command_recorder& recorder, MTL::Texture* source, u32 input_content_width, u32 input_content_height, u32 width, u32 height)
	{
		if (!m_supported || !source)
		{
			return nullptr;
		}

		if (source->textureType() != MTL::TextureType2D || source->sampleCount() != 1)
		{
			return nullptr;
		}

		const MTL::PixelFormat pixel_format = source->pixelFormat();
		if (!is_supported_format(pixel_format))
		{
			return nullptr;
		}

		const u32 input_width = static_cast<u32>(source->width());
		const u32 input_height = static_cast<u32>(source->height());

		if (!metalfx::is_enlargement(input_width, input_height, width, height) ||
			!metalfx::can_upscale(true, true, input_width, input_height, input_content_width, input_content_height, width, height))
		{
			return nullptr;
		}

		++m_use_serial;
		collect_retired();

		const metalfx::scaler_key key =
			metalfx::make_scaler_key(input_width, input_height, width, height, static_cast<u32>(pixel_format), static_cast<u32>(pixel_format));
		if (!m_stability.observe(key))
		{
			// The extent is still moving.  The compose filter handles this frame;
			// do not create a scaler that the next frame would replace.
			return nullptr;
		}

		MTL4FX::SpatialScaler* scaler = acquire_scaler(static_cast<u32>(pixel_format), input_width, input_height, width, height);

		if (!scaler)
		{
			return nullptr;
		}

		const MTL::TextureUsage color_usage = scaler->colorTextureUsage();
		if ((source->usage() & color_usage) != color_usage)
		{
			return nullptr;
		}

		const MTL::TextureUsage output_usage = scaler->outputTextureUsage();
		MTL::Texture* output = ensure_output(static_cast<u32>(pixel_format), width, height, static_cast<u64>(output_usage));

		if (!output)
		{
			return nullptr;
		}

		const bool encoded = recorder.encode_spatial_scaler(scaler, source, output, input_content_width, input_content_height);

		// The scaler's texture properties retain their assignments.  The backend
		// owns these images through its completion timelines, so clear the
		// references after encoding instead of keeping old snapshots alive in a
		// cached scaler.
		scaler->setColorTexture(nullptr);
		scaler->setOutputTexture(nullptr);

		return encoded ? output : nullptr;
	}
} // namespace mtl

#endif // RSX_ENABLE_METAL4
