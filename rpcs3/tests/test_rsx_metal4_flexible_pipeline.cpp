#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLProgramPipeline.h"

#ifdef RSX_ENABLE_METAL4

#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace
{
	mtl::pipeline_properties body_properties()
	{
		mtl::pipeline_properties properties;
		properties.color_format = rsx::surface_color_format::a8r8g8b8;
		properties.attachment_count = 2;
		properties.sample_count = 1;
		properties.blend.enable_mask = 1;
		properties.write_mask[0] = MTL::ColorWriteMaskAll;
		properties.input_primitive_topology = MTL::PrimitiveTopologyClassTriangle;
		return properties;
	}
}

TEST(MTLPipelineBodyKey, OutputStateDoesNotChangeTheBody)
{
	const mtl::pipeline_properties base = body_properties();
	const mtl::pipeline_body_key key = mtl::make_pipeline_body_key(11, 22, base);

	mtl::pipeline_properties output = base;
	output.color_format = rsx::surface_color_format::b8;
	output.attachment_count = 4;
	output.blend.enable_mask = 0;
	output.write_mask[0] = MTL::ColorWriteMaskRed;

	EXPECT_EQ(key, mtl::make_pipeline_body_key(11, 22, output));
	EXPECT_EQ(rpcs3::hash_struct(key), rpcs3::hash_struct(mtl::make_pipeline_body_key(11, 22, output)));
}

TEST(MTLPipelineBodyKey, BodyStateChangesTheKey)
{
	const mtl::pipeline_properties base = body_properties();
	const mtl::pipeline_body_key key = mtl::make_pipeline_body_key(11, 22, base);

	EXPECT_NE(key, mtl::make_pipeline_body_key(12, 22, base));
	EXPECT_NE(key, mtl::make_pipeline_body_key(11, 23, base));

	mtl::pipeline_properties changed = base;
	changed.sample_count = 4;
	EXPECT_NE(key, mtl::make_pipeline_body_key(11, 22, changed));

	changed = base;
	changed.alpha_to_coverage = true;
	EXPECT_NE(key, mtl::make_pipeline_body_key(11, 22, changed));

	changed = base;
	changed.alpha_to_one = true;
	EXPECT_NE(key, mtl::make_pipeline_body_key(11, 22, changed));

	changed = base;
	changed.emulate_clip_distances = true;
	EXPECT_NE(key, mtl::make_pipeline_body_key(11, 22, changed));

	changed = base;
	changed.raster_enabled = false;
	EXPECT_NE(key, mtl::make_pipeline_body_key(11, 22, changed));

	changed = base;
	changed.input_primitive_topology = MTL::PrimitiveTopologyClassPoint;
	EXPECT_NE(key, mtl::make_pipeline_body_key(11, 22, changed));
}

TEST(MTLPipelineOutputKey, OutputStateChangesTheKeyAndCanonicalisesBlend)
{
	const mtl::pipeline_properties base = body_properties();
	const mtl::pipeline_output_key key = mtl::make_pipeline_output_key(base);

	mtl::pipeline_properties changed = base;
	changed.color_format = rsx::surface_color_format::b8;
	EXPECT_NE(key, mtl::make_pipeline_output_key(changed));

	changed = base;
	changed.attachment_count = 4;
	EXPECT_NE(key, mtl::make_pipeline_output_key(changed));

	changed = base;
	changed.blend.enable_mask = 0;
	EXPECT_NE(key, mtl::make_pipeline_output_key(changed));

	changed = base;
	changed.write_mask[0] = MTL::ColorWriteMaskRed;
	EXPECT_NE(key, mtl::make_pipeline_output_key(changed));
	EXPECT_NE(rpcs3::hash_struct(key), rpcs3::hash_struct(mtl::make_pipeline_output_key(changed)));

	// A disabled blend ignores its dead factors, so two such states are one key.
	mtl::pipeline_properties disabled = base;
	disabled.blend.enable_mask = 0;
	mtl::pipeline_properties disabled_other = disabled;
	disabled_other.blend.source_rgb = rsx::blend_factor::src_color;
	EXPECT_EQ(mtl::make_pipeline_output_key(disabled), mtl::make_pipeline_output_key(disabled_other));
}

TEST(MTLPipelinePacking, PackingFragmentProgramIsFlaggedForFullCompile)
{
	const auto mov = [](bool end)
	{
		return std::array<u32, 4>{ (1u << 16) | (end ? (1u << 8) : 0u), 0u, 0u, 0u };
	};

	const auto pack = [](bool end)
	{
		return std::array<u32, 4>{ (0x13u << 16) | (end ? (1u << 8) : 0u), 0u, 0u, 0u };
	};

	const auto encode = [](const std::vector<std::array<u32, 4>>& program)
	{
		std::vector<u8> bytes;
		bytes.reserve(program.size() * 16);

		for (const auto& instruction : program)
		{
			for (const u32 word : instruction)
			{
				bytes.push_back(static_cast<u8>(word));
				bytes.push_back(static_cast<u8>(word >> 8));
				bytes.push_back(static_cast<u8>(word >> 16));
				bytes.push_back(static_cast<u8>(word >> 24));
			}
		}

		return bytes;
	};

	std::vector<u8> plain = encode({ mov(true) });
	RSXFragmentProgram plain_program;
	plain_program.data = plain.data();
	plain_program.ucode_length = static_cast<u32>(plain.size());
	plain_program.total_length = plain_program.ucode_length;

	mtl::fragment_program plain_result;
	mtl::MTLTraits::recompile_fragment_program(plain_program, plain_result, 1);
	EXPECT_FALSE(plain_result.has_pack_instructions);

	std::vector<u8> packing = encode({ pack(true) });
	RSXFragmentProgram packing_program;
	packing_program.data = packing.data();
	packing_program.ucode_length = static_cast<u32>(packing.size());
	packing_program.total_length = packing_program.ucode_length;

	mtl::fragment_program packing_result;
	mtl::MTLTraits::recompile_fragment_program(packing_program, packing_result, 2);
	EXPECT_TRUE(packing_result.has_pack_instructions);
}

TEST(MTLFlexiblePipelineCache, DisabledCacheAndPackingFragmentsKeepTheFullCompilePath)
{
	mtl::flexible_pipeline_cache cache;
	mtl::fragment_program fragment;

	EXPECT_FALSE(mtl::uses_flexible_pipeline(fragment, nullptr));
	EXPECT_FALSE(mtl::uses_flexible_pipeline(fragment, &cache));

	cache.set_enabled(true);
	EXPECT_TRUE(cache.enabled());
	EXPECT_TRUE(mtl::uses_flexible_pipeline(fragment, &cache));

	fragment.has_pack_instructions = true;
	EXPECT_FALSE(mtl::uses_flexible_pipeline(fragment, &cache));

	cache.set_enabled(false);
	fragment.has_pack_instructions = false;
	EXPECT_FALSE(mtl::uses_flexible_pipeline(fragment, &cache));
}

TEST(MTLFlexiblePipelineCache, ConcurrentRequestsRetryFailureAndThenCapAttempts)
{
	mtl::flexible_pipeline_cache cache;
	const mtl::pipeline_body_key key = mtl::make_pipeline_body_key(1, 2, body_properties());
	std::atomic<u32> builds{0};

	const auto build = [&builds]() -> MTL::RenderPipelineState*
	{
		builds.fetch_add(1, std::memory_order_relaxed);
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
		return nullptr;
	};

	std::vector<std::thread> threads;
	for (u32 i = 0; i < 4; ++i)
	{
		threads.emplace_back([&] { EXPECT_EQ(cache.get_or_build(key, build), nullptr); });
	}

	for (std::thread& thread : threads)
	{
		thread.join();
	}

	EXPECT_EQ(builds.load(), 3u);
	EXPECT_EQ(cache.get_or_build(key, build), nullptr);
	EXPECT_EQ(builds.load(), 3u);

	const mtl::flexible_pipeline_cache::stats state = cache.snapshot();
	EXPECT_EQ(state.unspecialized_builds, 3u);
}

TEST(MTLFlexiblePipelineCache, TierTwoQueueOrdersByPriorityAndPausesForFirstUse)
{
	mtl::flexible_pipeline_cache cache;
	std::atomic<bool> paused{true};
	cache.set_first_use_gate([&paused] { return paused.load(std::memory_order_acquire); });

	std::mutex order_mutex;
	std::vector<u32> order;
	const auto make_key = [](u32 vertex_id)
	{
		mtl::pipeline_full_key key;
		key.vertex_id = vertex_id;
		key.fragment_id = 99;
		key.properties = body_properties();
		return key;
	};

	for (u32 id = 1; id <= 3; ++id)
	{
		EXPECT_TRUE(cache.queue_full_compile(make_key(id), id, [&order, &order_mutex, id]() -> MTL::RenderPipelineState*
		{
			std::lock_guard lock(order_mutex);
			order.push_back(id);
			return nullptr;
		}));
	}

	// A duplicate key is rejected while it is queued or ready.
	EXPECT_FALSE(cache.queue_full_compile(make_key(2), 10, []() -> MTL::RenderPipelineState* { return nullptr; }));
	EXPECT_TRUE(cache.has_full_state(make_key(2)));

	// Paused for first use: no task may run yet.
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	{
		std::lock_guard lock(order_mutex);
		EXPECT_TRUE(order.empty());
	}

	paused.store(false, std::memory_order_release);

	for (int i = 0; i < 200 && !cache.tier2_idle(); ++i)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}

	EXPECT_TRUE(cache.tier2_idle());
	{
		std::lock_guard lock(order_mutex);
		ASSERT_EQ(order.size(), 3u);
		EXPECT_EQ(order[0], 3u);
		EXPECT_EQ(order[1], 2u);
		EXPECT_EQ(order[2], 1u);
	}

	const mtl::flexible_pipeline_cache::stats state = cache.snapshot();
	EXPECT_EQ(state.tier2_queued, 3u);
	EXPECT_EQ(state.tier2_completed, 3u);
}

TEST(MTLFlexiblePipelineCache, ShutdownDropsQueuedBuildsAndRejectsMore)
{
	mtl::flexible_pipeline_cache cache;
	std::atomic<bool> paused{true};
	cache.set_first_use_gate([&paused] { return paused.load(std::memory_order_acquire); });

	std::atomic<u32> destroyed{0};
	struct build_token
	{
		explicit build_token(std::atomic<u32>& counter)
			: count(counter)
		{
		}

		std::atomic<u32>& count;
		~build_token()
		{
			count.fetch_add(1, std::memory_order_relaxed);
		}
	};

	mtl::pipeline_full_key key;
	key.vertex_id = 1;
	key.fragment_id = 2;
	key.properties = body_properties();

	auto token = std::make_shared<build_token>(destroyed);
	EXPECT_TRUE(cache.queue_full_compile(key, 1, [token = std::move(token)]() -> MTL::RenderPipelineState*
	{
		return nullptr;
	}));

	// The gated task is still queued; shutdown must destroy its closure (and the
	// program references it owns) rather than leaving them for the destructor.
	cache.shutdown();
	EXPECT_EQ(destroyed.load(std::memory_order_relaxed), 1u);
	EXPECT_TRUE(cache.tier2_idle());
	EXPECT_FALSE(cache.queue_full_compile(key, 1, []() -> MTL::RenderPipelineState* { return nullptr; }));
}

TEST(MTLFlexiblePipelineCache, CountersTrackTheTwoLevels)
{
	mtl::flexible_pipeline_cache cache;
	cache.note_specialized();
	cache.note_full_compile();
	cache.note_fallback();

	const mtl::flexible_pipeline_cache::stats state = cache.snapshot();
	EXPECT_EQ(state.specializations, 1u);
	EXPECT_EQ(state.full_compiles, 1u);
	EXPECT_EQ(state.fallbacks, 1u);
}

#if defined(__APPLE__)
TEST(MTLFlexiblePipeline, DeviceBuildsUnspecializedBodyAndSpecializesOutput)
{
	MTL::Device* device = MTL::CreateSystemDefaultDevice();
	if (!device)
	{
		GTEST_SKIP() << "no Metal device";
	}

	if (!device->supportsFamily(MTL::GPUFamily::GPUFamilyMetal4))
	{
		device->release();
		GTEST_SKIP() << "Metal 4 is not supported";
	}

	MTL4::CompilerDescriptor* compiler_descriptor = MTL4::CompilerDescriptor::alloc()->init();
	MTL4::Compiler* compiler = device->newCompiler(compiler_descriptor, nullptr);
	compiler_descriptor->release();
	ASSERT_NE(compiler, nullptr);

	static const char* msl = R"(
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; };
vertex VOut vs(uint id [[vertex_id]]) { VOut o; o.pos = float4(float(id & 1), float((id >> 1) & 1), 0, 1); return o; }
fragment float4 fs(VOut in [[stage_in]]) { return float4(1, 0, 0, 1); }
)";

	MTL4::LibraryDescriptor* library_descriptor = MTL4::LibraryDescriptor::alloc()->init();
	library_descriptor->setSource(NS::String::string(msl, NS::UTF8StringEncoding));
	NS::Error* error = nullptr;
	MTL::Library* library = compiler->newLibrary(library_descriptor, &error);
	library_descriptor->release();
	ASSERT_NE(library, nullptr);

	MTL4::LibraryFunctionDescriptor* vertex_function = MTL4::LibraryFunctionDescriptor::alloc()->init();
	vertex_function->setLibrary(library);
	vertex_function->setName(NS::String::string("vs", NS::UTF8StringEncoding));

	MTL4::LibraryFunctionDescriptor* fragment_function = MTL4::LibraryFunctionDescriptor::alloc()->init();
	fragment_function->setLibrary(library);
	fragment_function->setName(NS::String::string("fs", NS::UTF8StringEncoding));

	const mtl::pipeline_properties properties = body_properties();

	MTL4::RenderPipelineDescriptor* body_descriptor = MTL4::RenderPipelineDescriptor::alloc()->init();
	body_descriptor->setVertexFunctionDescriptor(vertex_function);
	body_descriptor->setFragmentFunctionDescriptor(fragment_function);
	mtl::apply_unspecialized_pipeline_properties(body_descriptor, properties);

	error = nullptr;
	MTL::RenderPipelineState* body = compiler->newRenderPipelineState(body_descriptor, nullptr, &error);
	body_descriptor->release();
	ASSERT_NE(body, nullptr);

	MTL4::RenderPipelineDescriptor* output_descriptor = MTL4::RenderPipelineDescriptor::alloc()->init();
	mtl::apply_pipeline_output_properties(output_descriptor, properties);

	error = nullptr;
	MTL::RenderPipelineState* specialized = compiler->newRenderPipelineStateBySpecialization(output_descriptor, body, &error);
	output_descriptor->release();
	EXPECT_NE(specialized, nullptr);

	if (specialized)
	{
		specialized->release();
	}

	body->release();
	fragment_function->release();
	vertex_function->release();
	library->release();
	compiler->release();
	device->release();
}
#endif

#endif // RSX_ENABLE_METAL4
