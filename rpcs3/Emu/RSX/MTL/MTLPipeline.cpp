#include "MTLPipeline.h"

#ifdef RSX_ENABLE_METAL4

#include "Emu/RSX/gcm_enums.h"
#include "MTLFormats.h"

#include <algorithm>

namespace mtl
{
	namespace
	{
		// `blend_state` has no operator==, so compare it field by field; a
		// memcmp would read padding.  The comparison is on
		// the canonical key, so state that does not reach the descriptor cannot
		// build a second pipeline.
		bool same_blend_state(const blend_state& a, const blend_state& b)
		{
			const blend_key ka = make_blend_key(a);
			const blend_key kb = make_blend_key(b);
			return ka.enable_mask == kb.enable_mask && ka.source_rgb == kb.source_rgb && ka.source_a == kb.source_a &&
			       ka.destination_rgb == kb.destination_rgb && ka.destination_a == kb.destination_a && ka.equation_rgb == kb.equation_rgb &&
			       ka.equation_a == kb.equation_a && ka.logic_op_enabled == kb.logic_op_enabled;
		}
	} // namespace

	bool operator==(const pipeline_properties& a, const pipeline_properties& b)
	{
		return a.color_format == b.color_format && a.attachment_count == b.attachment_count && a.sample_count == b.sample_count &&
		       a.alpha_to_coverage == b.alpha_to_coverage && a.alpha_to_one == b.alpha_to_one &&
		       a.emulate_clip_distances == b.emulate_clip_distances && a.raster_enabled == b.raster_enabled &&
		       same_blend_state(a.blend, b.blend) && a.write_mask == b.write_mask &&
		       a.input_primitive_topology == b.input_primitive_topology;
	}

	bool operator==(const pipeline_body_key& a, const pipeline_body_key& b)
	{
		return a.vertex_id == b.vertex_id && a.fragment_id == b.fragment_id && a.sample_count == b.sample_count &&
		       a.alpha_to_coverage == b.alpha_to_coverage && a.alpha_to_one == b.alpha_to_one &&
		       a.emulate_clip_distances == b.emulate_clip_distances && a.raster_enabled == b.raster_enabled &&
		       a.input_primitive_topology == b.input_primitive_topology;
	}

	bool operator==(const pipeline_output_key& a, const pipeline_output_key& b)
	{
		return a.color_format == b.color_format && a.attachment_count == b.attachment_count && same_blend_state(a.blend, b.blend) &&
		       a.write_mask == b.write_mask;
	}

	pipeline_body_key make_pipeline_body_key(u32 vertex_id, u32 fragment_id, const pipeline_properties& properties)
	{
		pipeline_body_key key;
		key.vertex_id = vertex_id;
		key.fragment_id = fragment_id;
		key.sample_count = properties.sample_count;
		key.alpha_to_coverage = properties.alpha_to_coverage;
		key.alpha_to_one = properties.alpha_to_one;
		key.emulate_clip_distances = properties.emulate_clip_distances;
		key.raster_enabled = properties.raster_enabled;
		key.input_primitive_topology = properties.input_primitive_topology;
		return key;
	}

	pipeline_output_key make_pipeline_output_key(const pipeline_properties& properties)
	{
		pipeline_output_key key;
		key.color_format = properties.color_format;
		key.attachment_count = properties.attachment_count;
		key.blend = properties.blend;
		key.write_mask = properties.write_mask;
		return key;
	}

	MTL::PrimitiveTopologyClass get_primitive_topology_class(rsx::primitive_type mode)
	{
		switch (mode)
		{
		case rsx::primitive_type::points: return MTL::PrimitiveTopologyClassPoint;
		case rsx::primitive_type::lines:
		case rsx::primitive_type::line_loop:
		case rsx::primitive_type::line_strip: return MTL::PrimitiveTopologyClassLine;
		case rsx::primitive_type::triangles:
		case rsx::primitive_type::triangle_strip:
		case rsx::primitive_type::triangle_fan:
		case rsx::primitive_type::quads:
		case rsx::primitive_type::quad_strip:
		case rsx::primitive_type::polygon: return MTL::PrimitiveTopologyClassTriangle;
		default: return MTL::PrimitiveTopologyClassTriangle;
		}
	}

	void apply_pipeline_body_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties)
	{
		if (!descriptor)
		{
			return;
		}

		descriptor->setRasterSampleCount(properties.sample_count);

		// Alpha-to-coverage and alpha-to-one are descriptor state in Metal 4, not
		// encoder state.
		descriptor->setAlphaToCoverageState(
			properties.alpha_to_coverage ? MTL4::AlphaToCoverageStateEnabled : MTL4::AlphaToCoverageStateDisabled);
		descriptor->setAlphaToOneState(properties.alpha_to_one ? MTL4::AlphaToOneStateEnabled : MTL4::AlphaToOneStateDisabled);

		descriptor->setRasterizationEnabled(properties.raster_enabled);
		descriptor->setInputPrimitiveTopology(properties.input_primitive_topology);
	}

	void apply_pipeline_output_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties)
	{
		if (!descriptor)
		{
			return;
		}

		// The count is caller-supplied and color_target_mask is an unclamped popcount
		//, so bound the walk by the write-mask array.  The blend
		// applier takes the same count, or the two would disagree.
		const u32 attachment_count = std::min<u32>(properties.attachment_count, static_cast<u32>(properties.write_mask.size()));
		const MTL::PixelFormat color_format = get_surface_color_format(properties.color_format);
		MTL4::RenderPipelineColorAttachmentDescriptorArray* attachments = descriptor->colorAttachments();

		for (u32 index = 0; index < attachment_count; ++index)
		{
			MTL4::RenderPipelineColorAttachmentDescriptor* attachment = attachments->object(index);
			attachment->setPixelFormat(color_format);
			attachment->setWriteMask(properties.write_mask[index]);
		}

		// The blend state, the six factors and the operations are the landed
		// applier's job; it does not touch the pixel format or the write mask above.
		apply_blend_state(descriptor, properties.blend, attachment_count);
	}

	void apply_unspecialized_pipeline_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties)
	{
		if (!descriptor)
		{
			return;
		}

		apply_pipeline_body_properties(descriptor, properties);

		// Every attachment field is unspecialized so a later specialization can
		// supply the format, write mask and blend state without recompiling the
		// shader body.  Four slots cover the RSX MRT limit.
		MTL4::RenderPipelineColorAttachmentDescriptorArray* attachments = descriptor->colorAttachments();

		for (u32 index = 0; index < static_cast<u32>(properties.write_mask.size()); ++index)
		{
			MTL4::RenderPipelineColorAttachmentDescriptor* attachment = attachments->object(index);
			attachment->setPixelFormat(MTL::PixelFormatUnspecialized);
			attachment->setWriteMask(MTL::ColorWriteMaskUnspecialized);
			attachment->setBlendingState(MTL4::BlendStateUnspecialized);
			attachment->setSourceRGBBlendFactor(MTL::BlendFactorUnspecialized);
			attachment->setSourceAlphaBlendFactor(MTL::BlendFactorUnspecialized);
			attachment->setDestinationRGBBlendFactor(MTL::BlendFactorUnspecialized);
			attachment->setDestinationAlphaBlendFactor(MTL::BlendFactorUnspecialized);
			attachment->setRgbBlendOperation(MTL::BlendOperationUnspecialized);
			attachment->setAlphaBlendOperation(MTL::BlendOperationUnspecialized);
		}
	}

	void apply_pipeline_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties)
	{
		apply_pipeline_body_properties(descriptor, properties);
		apply_pipeline_output_properties(descriptor, properties);
	}
} // namespace mtl

#endif // RSX_ENABLE_METAL4
