#pragma once

#include "MTLBlendState.h"

#ifdef RSX_ENABLE_METAL4

#include "util/fnv_hash.hpp"

#include <array>

namespace mtl
{
	// The on-disk layout version of the guest pipeline list (`pipelines/metal/vN`
	// under the shader cache).  It covers the fields of `pipeline_properties`, the
	// way they hash into `pipeline_storage_hash`, and the shaders_cache entry
	// packing.  Bump it only for those; it is deliberately not the generated-code
	// key, because the list holds guest pipeline descriptions rather than MSL
	// The binary archive still uses code_generation_key().
	// Bumped for the packed-resolve pipelines and the interpreter block
	// changes; an old list can name a pipeline state the current code no longer
	// produces.
	constexpr u32 MTL_PIPELINE_LIST_VERSION = 3;

	// The PSO-relevant state of one draw: the Metal backend's
	// `backend_traits::pipeline_properties`.
	// It holds exactly the fields an immutable `MTL4::RenderPipelineDescriptor` is
	// built from, so two draws that differ in any field need a different pipeline
	// object and two that agree produce the same object.  The key must stay complete:
	// a field left out here silently reuses a wrong pipeline.
	//
	// Metal 4 keeps the cull mode, the winding, the fill mode, the depth bias, the
	// clip mode, the viewport and the scissor on the `MTL4::RenderCommandEncoder`,
	// and the depth and stencil attachment pixel formats on the render pass, so
	// none of them can enter a cached object.  The depth-stencil object, the stencil reference and the blend
	// colour are dynamic state too.
	struct pipeline_properties
	{
		// The colour attachment format, the attachment set and the MSAA count
		//
		rsx::surface_color_format color_format{};
		u8 attachment_count = 0;
		u8 sample_count = 1;

		// NV4097_SET_ANTI_ALIASING_CONTROL.  Metal 4 carries both
		// on the descriptor, so they key the object.
		bool alpha_to_coverage = false;
		bool alpha_to_one = false;

		// The shaders evaluate the guest's user clip planes themselves instead
		// of exporting gl_ClipDistance, so the generated stages and their
		// pipeline differ.
		bool emulate_clip_distances = false;

		// A triangle-class cull-both draw has no Metal cull mode, so the rasteriser is
		// dropped for it (culls_both_faces(); ).  The RSX culls
		// triangles only, so a point or line draw keeps the rasteriser.
		bool raster_enabled = true;

		// The whole latched `blend` cluster.  The alpha test
		// and the shade mode travel with it: they change the MSL, so a different value
		// already yields a different program id, and carrying them here therefore
		// costs no extra pipeline object.  `enable_mask` already has the MRT mask
		// applied, so the effective per-attachment blend bits
		// are complete and no separate colour-target mask is needed.
		blend_state blend{};

		// One entry per attachment.  A `std::array` of the `NS::UInteger`-based
		// `MTL::ColorWriteMask` has no padding, so it hashes by value.
		std::array<MTL::ColorWriteMask, 4> write_mask{};

		// The collapsed input-assembly family.  Metal 4 carries the class, not the
		// primitive list, on the descriptor.
		MTL::PrimitiveTopologyClass input_primitive_topology = MTL::PrimitiveTopologyClassUnspecified;
	};

	bool operator==(const pipeline_properties& a, const pipeline_properties& b);

	// The shader-body half of the key: the program pair and the descriptor
	// fields Metal 4 cannot specialize late.  The sample count, alpha-to-coverage,
	// alpha-to-one, rasterisation and primitive topology are fixed when the body
	// is built: the SDK exposes unspecialized values for the colour attachment
	// format, write mask and blend state only.  Colour formats, attachment count,
	// blend state and write masks are the output half; two draws that share a
	// body reuse one unspecialized pipeline and specialize only that output.
	//
	// The program ids already identify the generated MSL, including the vertex
	// input layout and any interpreter option that changes the body.  The
	// interpreter keeps its own option-keyed cache, so it never shares a body
	// with a program whose generated code differs.
	struct pipeline_body_key
	{
		u32 vertex_id = 0;
		u32 fragment_id = 0;
		u8 sample_count = 1;
		bool alpha_to_coverage = false;
		bool alpha_to_one = false;
		bool emulate_clip_distances = false;
		bool raster_enabled = true;
		MTL::PrimitiveTopologyClass input_primitive_topology = MTL::PrimitiveTopologyClassUnspecified;
	};

	// The output-stage half of the key.  Every field here has an unspecialized
	// Metal value, so a specialized pipeline can supply it without recompiling
	// the body.
	struct pipeline_output_key
	{
		rsx::surface_color_format color_format{};
		u8 attachment_count = 0;
		blend_state blend{};
		std::array<MTL::ColorWriteMask, 4> write_mask{};
	};

	bool operator==(const pipeline_body_key& a, const pipeline_body_key& b);
	bool operator==(const pipeline_output_key& a, const pipeline_output_key& b);

	pipeline_body_key make_pipeline_body_key(u32 vertex_id, u32 fragment_id, const pipeline_properties& properties);
	pipeline_output_key make_pipeline_output_key(const pipeline_properties& properties);

	// The RSX primitive family -> MTL::PrimitiveTopologyClass.  Point,
	// line and triangle cover every `rsx::primitive_type`.
	MTL::PrimitiveTopologyClass get_primitive_topology_class(rsx::primitive_type mode);

	// Build the immutable object from the key.  Blending is the landed applier's job
	// the pixel format and the write mask are set here because
	// `apply_blend_state` does not.
	void apply_pipeline_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties);

	// The body and output halves, for the flexible-pipeline path: the base
	// marks the attachment fields unspecialized, and the specialization
	// descriptor supplies only those attachment fields.
	void apply_pipeline_body_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties);
	void apply_pipeline_output_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties);
	void apply_unspecialized_pipeline_properties(MTL4::RenderPipelineDescriptor* descriptor, const pipeline_properties& properties);
} // namespace mtl

namespace rpcs3
{
	template <>
	inline usz hash_struct<mtl::pipeline_properties>(const mtl::pipeline_properties& properties)
	{
		// Combine per-field hashes.  The struct has padding, so a whole-struct byte
		// hash would not be deterministic; fold the individual fields in order.  A
		// commutative combine (XOR) would collide any two fields that swap, which
		// manufactures bucket collisions in a cache that holds thousands of objects.
		usz seed = hash_struct(properties.color_format);
		seed = hash64(seed, hash_struct(properties.attachment_count));
		seed = hash64(seed, hash_struct(properties.sample_count));
		seed = hash64(seed, hash_struct(properties.alpha_to_coverage));
		seed = hash64(seed, hash_struct(properties.alpha_to_one));
		seed = hash64(seed, hash_struct(properties.emulate_clip_distances));
		seed = hash64(seed, hash_struct(properties.raster_enabled));

		// Hash the canonical blend key, not the raw latched state.  The
		// descriptor a disabled or logic-op state produces is the same whatever
		// the dead factors say, and hashing them built duplicate pipelines.
		const mtl::blend_key blend = mtl::make_blend_key(properties.blend);
		seed = hash64(seed, hash_struct(blend.enable_mask));
		seed = hash64(seed, hash_struct(blend.source_rgb));
		seed = hash64(seed, hash_struct(blend.source_a));
		seed = hash64(seed, hash_struct(blend.destination_rgb));
		seed = hash64(seed, hash_struct(blend.destination_a));
		seed = hash64(seed, hash_struct(blend.equation_rgb));
		seed = hash64(seed, hash_struct(blend.equation_a));
		seed = hash64(seed, hash_struct(blend.logic_op_enabled));

		seed = hash64(seed, hash_struct(properties.write_mask));
		seed = hash64(seed, hash_struct(properties.input_primitive_topology));
		return hash_base(seed);
	}

	template <>
	inline usz hash_struct<mtl::pipeline_body_key>(const mtl::pipeline_body_key& key)
	{
		usz seed = hash_struct(key.vertex_id);
		seed = hash64(seed, hash_struct(key.fragment_id));
		seed = hash64(seed, hash_struct(key.sample_count));
		seed = hash64(seed, hash_struct(key.alpha_to_coverage));
		seed = hash64(seed, hash_struct(key.alpha_to_one));
		seed = hash64(seed, hash_struct(key.emulate_clip_distances));
		seed = hash64(seed, hash_struct(key.raster_enabled));
		seed = hash64(seed, hash_struct(key.input_primitive_topology));
		return hash_base(seed);
	}

	template <>
	inline usz hash_struct<mtl::pipeline_output_key>(const mtl::pipeline_output_key& key)
	{
		usz seed = hash_struct(key.color_format);
		seed = hash64(seed, hash_struct(key.attachment_count));

		const mtl::blend_key blend = mtl::make_blend_key(key.blend);
		seed = hash64(seed, hash_struct(blend.enable_mask));
		seed = hash64(seed, hash_struct(blend.source_rgb));
		seed = hash64(seed, hash_struct(blend.source_a));
		seed = hash64(seed, hash_struct(blend.destination_rgb));
		seed = hash64(seed, hash_struct(blend.destination_a));
		seed = hash64(seed, hash_struct(blend.equation_rgb));
		seed = hash64(seed, hash_struct(blend.equation_a));
		seed = hash64(seed, hash_struct(blend.logic_op_enabled));

		seed = hash64(seed, hash_struct(key.write_mask));
		return hash_base(seed);
	}
} // namespace rpcs3

namespace mtl
{
	struct pipeline_body_key_hash
	{
		usz operator()(const pipeline_body_key& key) const noexcept
		{
			return rpcs3::hash_struct(key);
		}
	};

	struct pipeline_output_key_hash
	{
		usz operator()(const pipeline_output_key& key) const noexcept
		{
			return rpcs3::hash_struct(key);
		}
	};
} // namespace mtl

#endif // RSX_ENABLE_METAL4
