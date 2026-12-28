#include "MTLDevice.h"

#ifdef RSX_ENABLE_METAL4

#include "cache_fingerprints.h"

static_assert(sizeof(MTL_GENERATOR_FP) == 13, "MTL_GENERATOR_FP must be twelve hex digits");
static_assert((MTL_GENERATOR_FP[0] >= '0' && MTL_GENERATOR_FP[0] <= '9') || (MTL_GENERATOR_FP[0] >= 'a' && MTL_GENERATOR_FP[0] <= 'f'),
	"MTL_GENERATOR_FP is not a digest");

#include "MTLInstrumentation.h"
#include "MTLMemoryLedger.h"
#include "MTLPipeline.h"
#include "MTLShader.h"
#include "Emu/CacheFlavour.h"

#include "Emu/Memory/vm.h"
#include "Emu/RSX/RSXThread.h"
#include "Emu/RSX/Utils/rsx_utils.h"
#include "Emu/cache_utils.hpp"
#include "Emu/system_config.h"
#include "rpcs3_version.h"
#include "util/fnv_hash.hpp"
#include "util/logs.hpp"
#include "util/vm.hpp"
#include "Utilities/File.h"

#include <dispatch/dispatch.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <pthread.h>
#include <string>
#include <sys/sysctl.h>
#include <unistd.h>
#include <vector>

namespace mtl
{
	void apply_debug_layer_environment()
	{
		// Called from the launcher before QApplication and the emulator start any
		// thread.  `overwrite` is 0, so a value the user set in their own
		// environment wins.  Metal reads these when the first device is created.
		if (g_cfg.video.debug_output)
		{
			setenv("MTL_DEBUG_LAYER", "1", 0);
			setenv("MTL_DEBUG_LAYER_ERROR_MODE", "nslog", 0);
		}
	}

	std::atomic<u32> g_abandoned_workers{0};

	// The operating system's memory-pressure level: 0 normal, 1 warning,
	// 2 critical.  Written by the dispatch source the device creates, read
	// by the present thread's pressure check.  A process atomic rather than
	// device state, so a handler that runs during teardown touches nothing
	// that is being destroyed.
	std::atomic<u32> g_system_pressure_level{0};

	// The source is its own context, so the handler needs no object pointer.
	void system_pressure_handler(void* context)
	{
		const u64 data = dispatch_source_get_data(static_cast<dispatch_source_t>(context));

		g_system_pressure_level.store((data & DISPATCH_MEMORYPRESSURE_CRITICAL) ? 2u :
									  (data & DISPATCH_MEMORYPRESSURE_WARN)     ? 1u :
																				  0u,
			std::memory_order_release);
	}

	u32 msl_math_mode_id()
	{
		// The value is part of every archive and shader-cache key, so a settings
		// change cannot load a binary built under another mode.
		switch (g_cfg.video.metal_math_mode.get())
		{
		case metal_math_mode::fast: return 1;
		case metal_math_mode::safe: return 2;
		case metal_math_mode::relaxed:
		default: return 0;
		}
	}

	u32 active_frame_slot_count()
	{
		const u32 configured = g_cfg.video.metal_frames_in_flight.get();
		return configured >= 2 && configured <= frame_slot_count ? configured : frame_slot_count;
	}

	std::string code_generation_key()
	{
		const u32 math = msl_math_mode_id();
		const u32 invariance = g_cfg.video.metal_invariance.get() ? 1u : 0u;
		const u32 clip = g_cfg.video.metal_clip_distance_emulation.get() ? 1u : 0u;
		const u32 steps = g_cfg.video.metal_interpreter_step_limit.get();

#ifndef NDEBUG
		// A development build changes its emitters between commits, so the
		// commit is part of the key and every build starts cold.
		return fmt::format("g%u-m%u-i%u-c%u-s%u-%s%s", MTL_GENERATOR_VERSION, math, invariance, clip, steps,
			rpcs3::get_commit_and_hash().second, RPCS3_CACHE_FLAVOUR);
#else
		// A release carries only the inputs a user can change, so an update that
		// does not touch the generator keeps its warm cache.  The flavour tag
		// keeps a dev archive out of a release cache.  The generator
		// fingerprint changes whenever an emitter source changes.
		return fmt::format(
			"g%u-m%u-i%u-c%u-s%u-%s%s", MTL_GENERATOR_VERSION, math, invariance, clip, steps, MTL_GENERATOR_FP, RPCS3_CACHE_FLAVOUR);
#endif
	}

	// Probe the flexible-pipeline path with a serializer-free compiler before the
	// persistent compiler exists, so the probe pipelines never enter the archive.
	// A transient compiler is released before the device's compiler is created.
	static bool probe_flexible_pipelines(MTL::Device* device)
	{
		if (!device)
		{
			return false;
		}

		MTL4::CompilerDescriptor* compiler_descriptor = MTL4::CompilerDescriptor::alloc()->init();
		MTL4::Compiler* compiler = device->newCompiler(compiler_descriptor, nullptr);
		compiler_descriptor->release();

		if (!compiler)
		{
			return false;
		}

		NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();

		static const char* probe_msl = R"(
#include <metal_stdlib>
using namespace metal;
struct ProbeVaryings { float4 position [[position]]; };
vertex ProbeVaryings probe_vertex(uint id [[vertex_id]])
{
	ProbeVaryings out;
	out.position = float4(float(id & 1), float((id >> 1) & 1), 0.0, 1.0);
	return out;
}
fragment float4 probe_fragment(ProbeVaryings in [[stage_in]])
{
	return float4(1.0, 0.0, 0.0, 1.0);
}
)";

		MTL::Library* library = nullptr;
		MTL4::LibraryFunctionDescriptor* vertex_function = nullptr;
		MTL4::LibraryFunctionDescriptor* fragment_function = nullptr;
		MTL::RenderPipelineState* body = nullptr;
		MTL::RenderPipelineState* specialized = nullptr;
		bool supported = false;

		do
		{
			NS::Error* error = nullptr;
			library = compile_msl(compiler, probe_msl, &error);

			if (!library)
			{
				break;
			}

			vertex_function = MTL4::LibraryFunctionDescriptor::alloc()->init();
			vertex_function->setLibrary(library);
			vertex_function->setName(NS::String::string("probe_vertex", NS::UTF8StringEncoding));

			fragment_function = MTL4::LibraryFunctionDescriptor::alloc()->init();
			fragment_function->setLibrary(library);
			fragment_function->setName(NS::String::string("probe_fragment", NS::UTF8StringEncoding));

			pipeline_properties properties;
			properties.color_format = rsx::surface_color_format::a8r8g8b8;
			properties.attachment_count = 1;
			properties.sample_count = 1;
			properties.blend.enable_mask = 1;
			properties.write_mask[0] = MTL::ColorWriteMaskAll;
			properties.input_primitive_topology = MTL::PrimitiveTopologyClassTriangle;

			MTL4::RenderPipelineDescriptor* body_descriptor = MTL4::RenderPipelineDescriptor::alloc()->init();
			body_descriptor->setVertexFunctionDescriptor(vertex_function);
			body_descriptor->setFragmentFunctionDescriptor(fragment_function);
			apply_unspecialized_pipeline_properties(body_descriptor, properties);

			error = nullptr;
			body = compiler->newRenderPipelineState(body_descriptor, nullptr, &error);
			body_descriptor->release();

			if (!body)
			{
				break;
			}

			MTL4::RenderPipelineDescriptor* output_descriptor = MTL4::RenderPipelineDescriptor::alloc()->init();
			apply_pipeline_output_properties(output_descriptor, properties);

			error = nullptr;
			specialized = compiler->newRenderPipelineStateBySpecialization(output_descriptor, body, &error);
			output_descriptor->release();
			supported = specialized != nullptr;
		} while (false);

		if (specialized)
		{
			specialized->release();
		}

		if (body)
		{
			body->release();
		}

		if (fragment_function)
		{
			fragment_function->release();
		}

		if (vertex_function)
		{
			vertex_function->release();
		}

		if (library)
		{
			library->release();
		}

		pool->release();
		compiler->release();
		return supported;
	}

	// The text of a framework error, with the domain and code, because a failure
	// can carry an error object whose description is empty.
	static std::string archive_error_text(NS::Error* error)
	{
		if (!error)
		{
			return "no error object";
		}

		const char* domain = error->domain() ? error->domain()->utf8String() : "?";
		const char* text = error->localizedDescription() ? error->localizedDescription()->utf8String() : "?";
		return fmt::format("%s (%s, code %lld)", text, domain, static_cast<long long>(error->code()));
	}

	// The OS build, not only its major version.  A point release can carry a
	// different Metal compiler, and an archive keyed only on "27" would then load
	// binaries another build produced.
	static std::string macos_build()
	{
		char build[64]{};
		size_t length = sizeof(build);

		if (sysctlbyname("kern.osversion", build, &length, nullptr, 0) != 0 || !build[0])
		{
			return "unknown";
		}

		return std::string(build);
	}

	// Concurrent MTL4 compiler instances corrupted the heap before macOS 27
	// beta 5.  The major version alone does not separate the betas from the fixed
	// release, and beta and seed builds carry a letter suffix, so coexistence
	// requires a 27+ release build.
	bool concurrent_compilers_safe()
	{
		if (macos_major() < 27)
		{
			return false;
		}

		const std::string build = macos_build();
		return !build.empty() && std::isdigit(static_cast<unsigned char>(build.back())) != 0;
	}

	// Two devices can share a registryID value across boots, and a machine
	// that switches GPUs would then load the other device's archive.  The name is
	// part of the key, hashed because it contains spaces and can be long.
	static u64 device_name_key(MTL::Device* device)
	{
		const char* name = (device && device->name()) ? device->name()->utf8String() : nullptr;
		u64 hash = rpcs3::fnv_seed;

		for (const char* it = name; it && *it; ++it)
		{
			hash = rpcs3::hash64(hash, static_cast<unsigned char>(*it));
		}

		return hash;
	}

	// The fixed-pipeline archive sits beside the rotating one with the same
	// device, OS and code-generation key.  Diagnostic switches carry through to
	// both prefixes, so a probe run never writes either archive a normal run
	// loads.
	static std::string fixed_archive_prefix(const std::string& rotating_prefix)
	{
		if (rotating_prefix.empty())
		{
			return {};
		}

		const auto slash = rotating_prefix.find_last_of('/');
		const usz name_start = slash == std::string::npos ? 0 : slash + 1;
		static constexpr char rotating_name[] = "archive-";

		if (rotating_prefix.compare(name_start, sizeof(rotating_name) - 1, rotating_name) != 0)
		{
			return {};
		}

		return rotating_prefix.substr(0, name_start) + "interpreter-" + rotating_prefix.substr(name_start + sizeof(rotating_name) - 1);
	}

	// An archive whose key does not match this device, OS build and code
	// generation can never be loaded, and nothing else prunes it.  A stale
	// archive is not just wasted disk: an old one can hold a pipeline this build
	// no longer generates.  Both archive namespaces are pruned against their
	// own base key, so a diagnostic suffix on the kept run is not deleted.
	static void prune_stale_archives(
		const std::string& directory, const std::string& keep_archive_prefix, const std::string& keep_interpreter_prefix)
	{
		fs::dir entries(directory);

		if (!entries)
		{
			return;
		}

		std::vector<std::string> stale;

		for (auto&& entry : entries)
		{
			if (entry.is_directory)
			{
				continue;
			}

			const bool rotating = entry.name.rfind("archive-", 0) == 0;
			const bool fixed = entry.name.rfind("interpreter-", 0) == 0;

			if (!rotating && !fixed)
			{
				continue;
			}

			if (entry.name.rfind(rotating ? keep_archive_prefix : keep_interpreter_prefix, 0) == 0)
			{
				continue;
			}

			stale.push_back(directory + "/" + entry.name);
		}

		for (const std::string& path : stale)
		{
			fs::remove_file(path);
		}
	}

	u32 macos_major()
	{
		char version[16]{};
		size_t length = sizeof(version);
		if (sysctlbyname("kern.osproductversion", version, &length, nullptr, 0) != 0)
		{
			return 0;
		}

		const auto dot = std::strchr(version, '.');
		const std::string major = dot ? std::string(version, dot - version) : std::string(version);
		const int value = std::atoi(major.c_str());
		return value > 0 ? static_cast<u32>(value) : 0u;
	}

	bool metal4_supported()
	{
		// KosmicKrisp refuses allocations on macOS 26 that can trigger a
		// known kernel panic; the same refusals apply here.  The product
		// floor is macOS 27, so the backend follows it rather than the raw API floor.
		if (__builtin_available(macOS 27.0, *))
		{
			return true;
		}

		rsx_log.error("Metal 4 requires macOS %u or newer on Apple silicon. Host reported: %u", metal4_offer_floor, macos_major());
		return false;
	}

	u32 device::performance_core_count()
	{
		u32 count = 0;
		usz size = sizeof(count);

		if (sysctlbyname("hw.perflevel0.physicalcpu", &count, &size, nullptr, 0) != 0)
		{
			return 0;
		}

		return count;
	}

	std::unique_ptr<device> device::create()
	{
		// init creates many autoreleased framework objects on the RSX thread, which
		// has no pool of its own.
		NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();
		auto dev = std::unique_ptr<device>(new device());
		const bool ok = dev->init();
		pool->release();

		if (!ok)
		{
			return nullptr;
		}

		return dev;
	}

	device::~device()
	{
		if (m_pressure_source)
		{
			dispatch_source_t source = static_cast<dispatch_source_t>(m_pressure_source);
			dispatch_source_cancel(source);
			dispatch_release(source);
			m_pressure_source = nullptr;
		}

		// The archive writer owns every serializer it was handed, so it must
		// finish before the generations and the device are released.
		stop_flush_worker();

		if (m_removal_observer)
		{
			NS::NotificationCenter::defaultCenter()->removeObserver(m_removal_observer);
			m_removal_observer = nullptr;
		}

		// Owned Metal objects release in reverse declaration order, which puts
		// the task options before the archive, the compilers before the serializer
		// generations that hold them, and the device last.
		m_compiler = nullptr;
		m_serializer = nullptr;

		// The window import's charge ends with the buffer; release it here so
		// the ledger drops the 256 MB before the device itself goes.
		m_window.buffer.reset();

		if (m_window.length)
		{
			memory_ledger::get().charge(mem_class::guest_import, -static_cast<s64>(m_window.length));
		}

		m_window = {};
	}

	MTL4::CommandQueue* device::recreate_queue(bool present)
	{
		if (!m_device)
		{
			return nullptr;
		}

		MTL4::CommandQueue* const queue = m_device->newMTL4CommandQueue();

		if (!queue)
		{
			// The device itself can no longer create a queue, which is the one case
			// that is a real loss.
			rsx_log.error("Metal 4: the replacement command queue could not be created");
			note_lost();
			return nullptr;
		}

		if (present)
		{
			if (m_present_queue && m_present_queue.get() != m_queue.get())
			{
				m_retired_queues.push_back(std::move(m_present_queue));
			}

			m_present_queue = queue;
			return queue;
		}

		if (m_queue)
		{
			// The retired queue keeps its own reference until teardown.
			m_retired_queues.push_back(m_queue);
		}

		// A present queue that fell back to the RSX queue follows the replacement;
		// otherwise the present side keeps its own queue and is untouched.
		const bool present_follows = (m_present_queue.get() == m_queue.get());
		m_queue = queue;

		if (present_follows)
		{
			m_present_queue = m_queue;
		}

		return queue;
	}

	// TODO(excise): whole-unit; level 1; one warning for each user setting this backend does not
	// read, and one coverage key for each.  A setting that is on and ignored is a
	// silent difference from the reference backends, so it must be visible.
	void report_ignored_settings()
	{
		struct ignored
		{
			const char* name;
			bool set;
		};

		const ignored settings[] = {
			// These name a facility the backend does not have, or a workaround that
		    // is already the permanent behaviour.  The rest of the old list is read
		    // by shared RSX code (readback, strict rendering, ZCULL sync) or is now
		    // wired into the Metal path (the shader math mode replaces the legacy
		    // fast-math toggle), so warning about it would be false.
			{"force_high_precision_z_buffer", g_cfg.video.force_high_precision_z_buffer.get()},
			{"disable_vertex_cache", g_cfg.video.disable_vertex_cache.get()},
		};

		for (u32 index = 0; index < ::size32(settings); ++index)
		{
			if (!settings[index].set)
			{
				continue;
			}

			// TODO(excise): level 1; a setting the backend ignores is a silent
			// behaviour difference, and level 2 classifies which one.
			MTL_WARN(1, "Metal 4: setting %s is ignored by this backend", settings[index].name);
			MTL_PROBE_HISTOGRAM(2, "setting ignored", index, settings[index].name);
		}
	}

	bool device::init()
	{
		if (!metal4_supported())
		{
			return false;
		}

#if MTL_DIAGNOSTICS
		// TODO(excise): level 1; the boot banner and the channel raise.
		probe::apply_log_level();

		// TODO(revert): while a probe level is set, drop the HLE channels the titles
		// under validation flood.  Ridge Racer 7 alone emits ~318k sys_spu/sys_event
		// lines and, at the FMV handoff, a PAMF demuxer spin of ~97k cellDmuxPamf
		// lines in a few seconds, which buries the probe output; an error still
		// prints.  This is a probe-run convenience and not part of the backend, so it
		// goes when the probe work ends.
		if (probe::at_least(1))
		{
			logs::set_level("sys_spu", logs::level::error);
			logs::set_level("sys_event", logs::level::error);
			logs::set_level("cellDmux", logs::level::error);
			logs::set_level("cellDmuxPamf", logs::level::error);
			logs::set_level("cellVdec", logs::level::error);
		}
#endif

		// The debug layer's environment was set by the launcher before any
		// thread existed (apply_debug_layer_environment).  Setting it here raced
		// getenv in every other thread, so it is deliberately not done again.

		m_device = MTL::CreateSystemDefaultDevice();
		if (!m_device)
		{
			rsx_log.error("No usable Metal device was found.");
			return false;
		}

		m_tier_multiplier = ::mtl::memory_tier_multiplier(m_device->recommendedMaxWorkingSetSize());

		// One account for every charged byte.  The budget is the unified GPU
		// memory limit, capped by the device's recommended working set so a
		// larger configured limit does not overcommit unified memory.  The
		// ledger keeps 95% of it as the hard growth cap.
		{
			const u64 recommended = m_device->recommendedMaxWorkingSetSize();
			const u64 configured = static_cast<u64>(g_cfg.video.vk.vram_allocation_limit.get()) * 0x100000;
			const u64 effective = recommended ? std::min(configured, recommended) : configured;
			memory_ledger::get().reset();
			memory_ledger::get().set_limits(effective, m_device->currentAllocatedSize());
		}

		// The operating system's own pressure reading, beside the device
		// totals: the budget ratio alone cannot tell a steady scene that
		// fits from a machine that is actually out of memory, and only the
		// second may drive the destructive escalation.
		{
			dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
				DISPATCH_MEMORYPRESSURE_CRITICAL | DISPATCH_MEMORYPRESSURE_WARN, dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0));

			if (source)
			{
				dispatch_set_context(source, source);
				dispatch_source_set_event_handler_f(source, &system_pressure_handler);
				dispatch_resume(source);
				m_pressure_source = source;
			}
		}

		if (!m_device->supportsFamily(MTL::GPUFamily::GPUFamilyMetal4))
		{
			const std::string gpu_name = m_device->name() ? m_device->name()->utf8String() : "unknown";
			rsx_log.error("Metal 4 is not supported on this GPU: %s", gpu_name);
			return false;
		}

		// Let the compiler keep more than one pipeline in flight.  The default is
		// NO, which serialises library and link work behind the RSX thread's
		// submission rate. On a 1P or 2P machine the compilers would
		// take the only fast cores, so leave the default there and let the pool
		// cap below keep the work small.
		if (const u32 p_cores = performance_core_count(); p_cores > 2)
		{
			m_device->setShouldMaximizeConcurrentCompilation(true);
		}

		// A device removal cannot be recovered by this backend.  The observer only
		// stops new shader submissions; the existing RSX fatal path stops the frame
		// loop.  The handler must not touch any cache or release a compiler object.
		NS::ObserverFunction removal_handler = [this](NS::Notification*)
		{
			note_lost();
		};
		m_removal_observer =
			NS::NotificationCenter::defaultCenter()->addObserver(MTL::DeviceWasRemovedNotification, nullptr, nullptr, removal_handler);

		m_queue = m_device->newMTL4CommandQueue();
		if (!m_queue)
		{
			// Init reports failure; it does not abort the process.  The
			// renderer's on_init translates this into a normal backend failure.
			rsx_log.error("Metal 4: MTL4 command queue creation failed");
			note_lost();
			return false;
		}

		// A second queue for the present side.  A drawable wait is a queue-wide
		// stall, so a present that waits on its drawable must not share the queue
		// the RSX thread commits to.  The present side is ordered behind the frame
		// it composes by a wait on the RSX completion event instead.
		m_present_queue = m_device->newMTL4CommandQueue();
		if (!m_present_queue)
		{
			// A second queue is an optimisation, never a requirement.  Fall
			// back to the RSX queue, where queue order already provides the
			// ordering the present thread's event wait would have given.
			rsx_log.error("Metal 4: MTL4 present queue creation failed; presenting on the RSX queue");
			m_present_queue = m_queue;
		}

		// The driver pipeline cache.  The prefix carries the GPU,
		// the OS version and every input that changes the generated code, because
		// an archive is a device slice and a stale one silently runs old binaries.
		// Each session and each flush writes its own file, so a
		// crash loses at most the pipelines compiled since the last flush.
		if (const std::string cache_root = rpcs3::cache::get_ppu_cache();
			g_cfg.video.metal_pipeline_archive && !g_cfg.video.disable_on_disk_shader_cache && !cache_root.empty())
		{
			// The directory is scanned once, so the pruning below uses the
			// same spelling the files have.
			const std::string archive_directory = cache_root + "shaders_cache/metal";
			const u64 name_key = device_name_key(m_device);
			const std::string build = macos_build();

			const std::string archive_key_tail = fmt::format("%llx-%llx-%s-%s",
				static_cast<unsigned long long>(m_device->registryID()), static_cast<unsigned long long>(name_key), build,
				code_generation_key());
			const std::string archive_key_prefix = "archive-" + archive_key_tail;
			const std::string fixed_key_prefix = "interpreter-" + archive_key_tail;

			m_archive_prefix = archive_directory + "/" + archive_key_prefix + "-";

			// EXCISE-BEGIN archive-diagnostic-suffix
			// TODO(excise): diagnostic.  A switch that changes a shader (the
			// alpha-test compile-out) must not write its
			// programs into the archive a normal run loads, or the change would
			// outlive the diagnostic.  Such a run gets its own prefix.
			std::string diagnostic_suffix;

			if (probe::variant("no-alpha-test"))
			{
				diagnostic_suffix += "-noalpha";
			}

			if (const std::string force = probe::variant_arg("force-fp"); !force.empty())
			{
				// TODO(excise): diagnostic.  The id list is part of the file name,
				// because an archive built while a different id was forced holds
				// that program's unforced pipeline; a name that ignored the list
				// would load it instead of compiling the forced source.
				std::string tag = force;
				std::replace(tag.begin(), tag.end(), ',', '_');
				diagnostic_suffix += "-forcefp" + tag;
			}

			if (const std::string force = probe::variant_arg("force-fp-tex"); !force.empty())
			{
				// TODO(excise): diagnostic; see the id list above.
				std::string tag = force;
				std::replace(tag.begin(), tag.end(), ',', '_');
				diagnostic_suffix += "-forcefpt" + tag;
			}

			if (!diagnostic_suffix.empty())
			{
				m_archive_prefix = archive_directory + "/" + archive_key_prefix + diagnostic_suffix + "-";
			}
			// EXCISE-END archive-diagnostic-suffix

			// The fixed-pipeline archive shares the diagnostic suffix the run
			// chose above, so both archives stay in the same namespace.
			m_fixed_archive_prefix = fixed_archive_prefix(m_archive_prefix);

			// The key, not the full name: a diagnostic variant is a suffix on the
			// same key, and pruning with the variant's own name would delete the
			// normal archive a probe run still wants to keep.
			prune_stale_archives(archive_directory, archive_key_prefix, fixed_key_prefix);

			// The PID separates two sessions that start in the same second,
			// which the previous one-second stamp could not.  A restart within a
			// second no longer overwrites the earlier session's -0.bin.
			m_session_stamp = fmt::format("%llu-%d", static_cast<unsigned long long>(std::time(nullptr)), static_cast<int>(::getpid()));

			// Two compilers may coexist only on macOS 27 release builds, where
			// concurrent compilation no longer corrupts the heap.
			m_rotation_enabled = concurrent_compilers_safe();
		}

		const bool supports_flexible_pipelines = probe_flexible_pipelines(m_device);

		MTL4::CompilerDescriptor* descriptor = MTL4::CompilerDescriptor::alloc()->init();

		// The serializer is what records the compiled pipelines.  It is created on
		// a cold start too, or nothing would ever be written.
		archive_generation generation;

		if (!m_archive_prefix.empty())
		{
			MTL4::PipelineDataSetSerializerDescriptor* serializer_descriptor = MTL4::PipelineDataSetSerializerDescriptor::alloc()->init();
			// CaptureBinaries alone.  The archive holds binaries, and asking for
			// the descriptors as well makes the flush fail with no error at all
			//
			serializer_descriptor->setConfiguration(MTL4::PipelineDataSetSerializerConfigurationCaptureBinaries);
			generation.serializer = m_device->newPipelineDataSetSerializer(serializer_descriptor);
			serializer_descriptor->release();

			if (generation.serializer)
			{
				descriptor->setPipelineDataSetSerializer(generation.serializer.get());
			}
			else
			{
				rsx_log.error("Metal: the pipeline data set serializer was not created. The driver pipeline cache is off.");
			}
		}

		// A second compiler only on a release where concurrent compilers are
		// safe: the archived compiler is retired at each rotation, so the
		// interpreter and fixed pipelines need one that stays alive for the
		// whole session.
		generation.compiler = m_device->newCompiler(descriptor, nullptr);
		descriptor->release();
		if (!generation.compiler)
		{
			rsx_log.error("Metal 4: MTL4 compiler creation failed");
			note_lost();
			return false;
		}

		m_generations.push_back(std::move(generation));
		m_compiler = m_generations.back().compiler.get();
		m_serializer = m_generations.back().serializer.get();
		m_next_rotation = std::chrono::steady_clock::now() + std::chrono::minutes(5);

		// The interpreter and the fixed internal pipelines compile once and keep
		// their compiler for the whole session, so they get a compiler separate
		// from the rotating generations.  The archived compiler is then free to
		// be retired at a rotation, and only idle generations are ever flushed.
		// The fixed compiler records into its own archive, written once at
		// teardown, so interpreter pipelines survive an archive window wipe
		// without being rotated with the rest.
		if (m_rotation_enabled)
		{
			MTL4::CompilerDescriptor* fixed_descriptor = MTL4::CompilerDescriptor::alloc()->init();

			if (!m_fixed_archive_prefix.empty())
			{
				MTL4::PipelineDataSetSerializerDescriptor* serializer_descriptor =
					MTL4::PipelineDataSetSerializerDescriptor::alloc()->init();
				serializer_descriptor->setConfiguration(MTL4::PipelineDataSetSerializerConfigurationCaptureBinaries);
				m_fixed_serializer = m_device->newPipelineDataSetSerializer(serializer_descriptor);
				serializer_descriptor->release();

				if (m_fixed_serializer)
				{
					fixed_descriptor->setPipelineDataSetSerializer(m_fixed_serializer.get());
				}
				else
				{
					rsx_log.error("Metal: the fixed-pipeline data set serializer was not created; fixed pipelines are not archived");
				}
			}

			m_fixed_compiler = m_device->newCompiler(fixed_descriptor, nullptr);
			fixed_descriptor->release();

			if (!m_fixed_compiler)
			{
				// Without a separate compiler the interpreter still holds
				// generation zero, so rotation has to stay off.
				rsx_log.error("Metal: the fixed-pipeline compiler was not created; archive rotation is off");
				m_rotation_enabled = false;
				m_fixed_serializer.reset();
			}
		}

		open_pipeline_archive();

		m_features.metal4_family = true;
		m_features.compiler_ok = true;
		m_features.supports_flexible_pipelines = supports_flexible_pipelines;
		// The native depth-bounds setter exists from Apple10 onward.  Earlier
		// families emulate it.
		m_features.native_depth_bounds = m_device->supportsFamily(MTL::GPUFamily::GPUFamilyApple10);

		if (!import_guest_window())
		{
			return false;
		}

#if MTL_DIAGNOSTICS
		// TODO(excise): level 2; the session classifier.  The device and the archive
		// state decide whether a run is a cold start or a warm start.
		MTL_PROBE_LATCH(2, "session/device created");
		report_ignored_settings();
#endif

		rsx_log.success("Metal 4 device initialized: %s", m_device->name() ? m_device->name()->utf8String() : "unknown");
		return true;
	}

	bool device::open_pipeline_archive()
	{
		if (m_archive_prefix.empty())
		{
			// TODO(excise): level 2; the on-disk shader cache is off.
			MTL_PROBE_LATCH(2, "session/archive off");
			return false;
		}

		// Load every archive of this device, OS and code generation, newest first,
		// so a crash only loses the last flush.  The fixed-pipeline archive joins
		// the same lookup, with its own small window because it is written once
		// per session and changes rarely.  The session that wrote an archive may
		// have been killed, so nothing beyond the file name is assumed.
		const std::filesystem::path directory = std::filesystem::path(m_archive_prefix).parent_path();
		const std::string file_prefix = std::filesystem::path(m_archive_prefix).filename().string();
		const std::string fixed_prefix = m_fixed_archive_prefix.empty()
			? std::string()
			: std::filesystem::path(m_fixed_archive_prefix).filename().string();

		struct archive_file
		{
			std::string path;
			std::filesystem::file_time_type time;
		};

		std::vector<archive_file> files;
		std::vector<archive_file> fixed_files;
		std::error_code error_code;

		// A `.tmp` is only an interrupted write when its session is gone.
		// The session stamp is `<time>-<pid>`, and a second instance writing the
		// same cache directory has a live PID: deleting its in-progress archive
		// would abort that session's flush.
		// A PID is reused, so a lock-free "is the process alive" probe alone
		// would keep a dead run's `.tmp` for as long as some other process holds
		// its number.  The stamp's own time separates two runs that share a PID.
		const std::string current_time = m_session_stamp.substr(0, m_session_stamp.find('-'));
		const long current_pid = static_cast<long>(::getpid());

		const auto session_is_live = [&](const std::string& name, const std::string& prefix)
		{
			std::string rest = name.substr(prefix.size());
			const auto time_dash = rest.find('-');

			if (time_dash == std::string::npos)
			{
				return false;
			}

			const std::string session_time = rest.substr(0, time_dash);

			rest.erase(0, time_dash + 1);
			const auto pid_end = rest.find('-');

			if (pid_end == std::string::npos || !pid_end)
			{
				return false;
			}

			const std::string pid_text = rest.substr(0, pid_end);
			long pid = 0;

			for (const char c : pid_text)
			{
				if (c < '0' || c > '9')
				{
					return false;
				}

				pid = pid * 10 + (c - '0');
			}

			if (pid <= 0)
			{
				return false;
			}

			// This process's own PID with another start time is an earlier run
			// that was killed, not a live writer.
			if (pid == current_pid && session_time != current_time)
			{
				return false;
			}

			// Signal 0 probes for existence without delivering anything.  A
			// process of another user returns EPERM, which still means alive.
			return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
		};

		for (const auto& entry : std::filesystem::directory_iterator(directory, error_code))
		{
			if (!entry.is_regular_file(error_code))
			{
				continue;
			}

			const std::string name = entry.path().filename().string();
			const bool rotating = name.size() > file_prefix.size() && name.compare(0, file_prefix.size(), file_prefix) == 0;
			const bool fixed = !fixed_prefix.empty() && name.size() > fixed_prefix.size() &&
				name.compare(0, fixed_prefix.size(), fixed_prefix) == 0;

			if (!rotating && !fixed)
			{
				continue;
			}

			const std::string& prefix = rotating ? file_prefix : fixed_prefix;

			// A `.tmp` is a write that a crash interrupted.  It is not a
			// loadable archive; drop it instead of letting the directory grow, but
			// leave a live instance's in-progress flush alone.
			if (entry.path().extension() == ".tmp")
			{
				if (!session_is_live(name, prefix))
				{
					std::filesystem::remove(entry.path(), error_code);
				}

				continue;
			}

			if (entry.path().extension() != ".bin")
			{
				continue;
			}

			(rotating ? files : fixed_files).push_back({entry.path().string(), entry.last_write_time(error_code)});
		}

		if (files.empty() && fixed_files.empty())
		{
			// TODO(excise): level 2; a cold start, so the archive has no shaders.
			MTL_PROBE_LATCH(2, "session/archive absent");
			return false;
		}

		const auto newest_first = [](const archive_file& a, const archive_file& b)
		{
			return a.time > b.time;
		};
		std::sort(files.begin(), files.end(), newest_first);
		std::sort(fixed_files.begin(), fixed_files.end(), newest_first);

		// Keep the newest thirty-two rotating archives and load every one of
		// them.  There is no compaction here: archives past the window are
		// deleted outright, so a pipeline that only they carry is compiled again
		// rather than recovered.  Each generation is flushed when it retires, so
		// a session's boot storm lands in its own file rather than needing a
		// larger window.  The fixed archive is written once per session and
		// changes rarely, so its window is much smaller.
		constexpr usz keep = 32;
		constexpr usz fixed_keep = 4;
		std::vector<ref<MTL4::Archive>> archives;
		std::string newest_path;
		std::filesystem::file_time_type newest_time{};

		// The URL and array objects are autoreleased; the RSX thread has no pool.
		NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();

		const auto load_files = [&](std::vector<archive_file>& list, usz window)
		{
			for (usz index = 0; index < list.size(); ++index)
			{
				if (index >= window)
				{
					std::filesystem::remove(list[index].path, error_code);
					continue;
				}

				NS::Error* error = nullptr;
				MTL4::Archive* archive = m_device->newArchive(
					NS::URL::fileURLWithPath(NS::String::string(list[index].path.c_str(), NS::UTF8StringEncoding)), &error);

				if (!archive)
				{
					// A rejected archive is a cold start, not a failure.
					// TODO(excise): level 2; the archive was rejected.
					MTL_PROBE_LATCH(2, "session/archive rejected");
					rsx_log.error("Metal: the pipeline archive %s was rejected: %s", list[index].path, archive_error_text(error));

					// A file the driver rejects will be rejected on every boot, so
					// it is deleted rather than retried forever.
					std::filesystem::remove(list[index].path, error_code);
					continue;
				}

				archives.emplace_back(archive);

				if (newest_path.empty() || list[index].time > newest_time)
				{
					newest_path = list[index].path;
					newest_time = list[index].time;
				}
			}
		};

		load_files(files, keep);
		load_files(fixed_files, fixed_keep);

		if (archives.empty())
		{
			pool->release();
			return false;
		}

		std::vector<const NS::Object*> lookup;
		lookup.reserve(archives.size());

		for (const ref<MTL4::Archive>& archive : archives)
		{
			lookup.push_back(reinterpret_cast<const NS::Object*>(archive.get()));
		}

		m_task_options = MTL4::CompilerTaskOptions::alloc()->init();
		m_task_options->setLookupArchives(NS::Array::array(lookup.data(), lookup.size()));

		// The array retains each archive.  The local references release the
		// creation references when this function returns.

		// TODO(excise): level 2; a warm start, so the archive supplies shaders.
		MTL_PROBE_LATCH(2, "session/archive loaded");
		rsx_log.notice("Metal: %zu pipeline archive(s) loaded, newest %s", archives.size(), newest_path);
		pool->release();
		return true;
	}

	bool device::flush_generation(archive_generation& generation)
	{
		if (!generation.serializer || generation.flushed || m_archive_prefix.empty())
		{
			return false;
		}

		// Hand the serializer to the writer.  The path is fixed here, on the
		// RSX thread, so the numbering follows the flush order; the destructive
		// write itself no longer stalls a frame.
		const std::string path = fmt::format("%s%s-%u.bin", m_archive_prefix, m_session_stamp, m_flush_index);

		generation.flushed = true;
		++m_flush_index;

		flush_task task;
		task.path = path;
		task.serializer = std::move(generation.serializer);

		start_flush_worker();

		{
			std::lock_guard lock(m_flush_mutex);
			m_flush_queue.push_back(std::move(task));
		}

		m_flush_wake.notify_one();
		return true;
	}

	void device::start_flush_worker()
	{
		std::lock_guard lock(m_flush_mutex);

		if (m_flush_worker.joinable())
		{
			return;
		}

		m_flush_stop = false;
		m_flush_worker = std::thread(
			[this]
			{
#ifdef __APPLE__
				// Archive flushes are pure background I/O, so they must not
			    // compete with the emulated threads for the performance cores.
				pthread_setname_np("Metal Archive");
				pthread_set_qos_class_self_np(QOS_CLASS_BACKGROUND, 0);
#endif
				for (;;)
				{
					flush_task task;

					{
						std::unique_lock lock(m_flush_mutex);
						m_flush_wake.wait(lock,
							[this]
							{
								return m_flush_stop || !m_flush_queue.empty();
							});

						if (m_flush_queue.empty())
						{
							if (m_flush_stop)
							{
								return;
							}

							continue;
						}

						// Flush in submission order.  The pop used to take
					    // the newest task, so a backlog drained backwards and the
					    // archive a draw waited on could be the last one written.
						task = std::move(m_flush_queue.front());
						m_flush_queue.pop_front();
					}

					run_flush_task(task);
				}
			});
	}

	void device::stop_flush_worker()
	{
		{
			std::lock_guard lock(m_flush_mutex);
			m_flush_stop = true;
		}

		m_flush_wake.notify_all();

		if (m_flush_worker.joinable())
		{
			m_flush_worker.join();
		}
	}

	void device::run_flush_task(flush_task& task)
	{
		if (!task.serializer)
		{
			return;
		}

		// TODO(excise): level 4; block timer.
		MTL_PERF_SCOPE(4, "archive/flush");

		// The flush builds URLs, strings and error objects; the worker has no
		// autorelease pool of its own.
		NS::AutoreleasePool* pool = NS::AutoreleasePool::alloc()->init();

		// Write beside the final name and rename only after the driver has
		// closed the file.  A crash mid-write then leaves a `.tmp` the next boot
		// deletes, not a truncated `.bin` it loads and rejects.
		const std::string temporary = task.path + ".tmp";

		std::error_code error_code;
		std::filesystem::create_directories(std::filesystem::path(task.path).parent_path(), error_code);

		NS::Error* error = nullptr;
		if (!task.serializer->serializeAsArchiveAndFlushToURL(
				NS::URL::fileURLWithPath(NS::String::string(temporary.c_str(), NS::UTF8StringEncoding)), &error))
		{
			// The flush is destructive, so a second call reports "nothing to
			// serialize"; each generation is therefore written once.
			rsx_log.error("Metal: the pipeline archive %s was not written: %s", temporary, archive_error_text(error));
			std::filesystem::remove(temporary, error_code);
			pool->release();
			return;
		}

		pool->release();

		std::filesystem::rename(temporary, task.path, error_code);

		if (error_code)
		{
			rsx_log.error("Metal: the pipeline archive %s could not be moved into place: %s", task.path, error_code.message());
			std::filesystem::remove(temporary, error_code);
			return;
		}

		// TODO(excise): level 2; the archive was written.
		MTL_PROBE_LATCH(2, "session/archive written");
		rsx_log.notice("Metal: pipeline archive written to %s", task.path);
	}

	void device::flush_pipeline_archive()
	{
		// Every generation still current is written, which includes generation
		// zero when rotation never ran (a system with one compiler, or a short
		// session).  The shader jobs have drained by the time this is called, so
		// no compile can still hold a serializer.
		for (archive_generation& generation : m_generations)
		{
			flush_generation(generation);
		}

		// The fixed-pipeline archive holds the interpreter and helper pipelines
		// and is written once, after their compilers have stopped creating
		// pipelines.  It never rotates; the write is destructive.
		if (m_fixed_serializer && !m_fixed_archive_prefix.empty())
		{
			const std::string path = fmt::format("%s%s-%u.bin", m_fixed_archive_prefix, m_session_stamp, m_flush_index);
			++m_flush_index;

			flush_task task;
			task.path = path;
			task.serializer = std::move(m_fixed_serializer);

			start_flush_worker();

			{
				std::lock_guard lock(m_flush_mutex);
				m_flush_queue.push_back(std::move(task));
			}

			m_flush_wake.notify_one();
		}
	}

	void device::maybe_rotate_archive(u64 compiled_pipelines, bool jobs_idle)
	{
		if (!m_rotation_enabled || m_generations.empty())
		{
			return;
		}

		if (!jobs_idle)
		{
			return;
		}

		const auto now = std::chrono::steady_clock::now();
		const bool count_reached = compiled_pipelines >= m_pipelines_at_rotation + 256;
		const bool time_reached = now >= m_next_rotation;

		if (!count_reached && !time_reached)
		{
			return;
		}

		// The new serializer and compiler record the next window.  The retired
		// generation is idle, so no link can still be using its compiler; its
		// serializer is flushed now, which is the crash-safe window.  The
		// interpreter and fixed pipelines use the separate fixed compiler and its
		// own archive, so generation zero retires like any other.
		archive_generation next;

		if (!m_archive_prefix.empty())
		{
			MTL4::PipelineDataSetSerializerDescriptor* serializer_descriptor = MTL4::PipelineDataSetSerializerDescriptor::alloc()->init();
			serializer_descriptor->setConfiguration(MTL4::PipelineDataSetSerializerConfigurationCaptureBinaries);
			next.serializer = m_device->newPipelineDataSetSerializer(serializer_descriptor);
		}

		MTL4::CompilerDescriptor* descriptor = MTL4::CompilerDescriptor::alloc()->init();

		if (next.serializer)
		{
			descriptor->setPipelineDataSetSerializer(next.serializer.get());
		}

		next.compiler = m_device->newCompiler(descriptor, nullptr);
		descriptor->release();

		if (!next.compiler)
		{
			rsx_log.error("Metal: archive rotation could not create a compiler; keeping the current one");
			return;
		}

		// Retire the current generation.  It is idle, so no link can still be using
		// its compiler; its serializer is written now, which is the crash-safe
		// window.  The index is captured before the push, because the vector
		// may reallocate and a reference would dangle.
		const u32 retired_index = m_current_generation;
		m_generations.push_back(std::move(next));
		m_current_generation = static_cast<u32>(m_generations.size()) - 1;
		m_compiler = m_generations.back().compiler.get();
		m_serializer = m_generations.back().serializer.get();
		m_pipelines_at_rotation = compiled_pipelines;
		m_next_rotation = std::chrono::steady_clock::now() + std::chrono::minutes(5);

		// Every generation is retired the same way, including generation zero.
		// The release bounds the memory a long session would otherwise keep in
		// dead compilers.
		{
			archive_generation& retired = m_generations[retired_index];
			flush_generation(retired);
			retired.serializer.reset();
			retired.compiler.reset();
		}
	}

	bool device::import_guest_window()
	{
		// Import the unprotected mirror, not the guest view: the no-copy
		// import requires every page of the range writable (Metal returns nil otherwise),
		// and the guest view carries protection::no pages — macOS/ARM reserves guest
		// memory PROT_NONE.  The mirror aliases the same guest RAM
		// and is how the renderers reach guest memory (vm::get_super_ptr).
		// The emulator owns the region, so the deallocator must not free it.  Make the
		// imported range read-write first; memory_protect is the mprotect alone, where
		// memory_commit would also prefault it with MADV_WILLNEED.
		//
		// Whether a guest page is mapped is decided from the guest view's page
		// flags (vm::check_addr and the texture cache's write tracking), never
		// from this range's protection.
		// Import local memory only (256 MB).  Main-memory ranges resolve
		// through per-range imports in the resource manager, made on mapping
		// notification or on first use.  Importing the whole 4 GiB address
		// space charges it all against the working-set budget: measured on an
		// A18 Pro, the full window counts 4294967296 bytes, which leaves about
		// a gigabyte under the 95% cap for everything else and the backend
		// starts refusing heaps within minutes.  The mirror is made writable
		// only over imported ranges (here, and at each block import), so the
		// protected guest view keeps its fault-detection pages elsewhere.
		constexpr u32 local_base = rsx::constants::local_mem_base;
		constexpr u64 local_size = 0x1000'0000ull;

		utils::memory_protect(vm::g_sudo_addr + local_base, local_size, utils::protection::rw);

		// The no-copy import may or may not count against currentAllocatedSize.
		// Record both sides once, so a pressure threshold that is off by the
		// import size is visible in the log instead of being inferred.
		const u64 allocated_before = m_device->currentAllocatedSize();
		m_window.buffer = m_device->newBuffer(vm::g_sudo_addr + local_base, local_size, MTL::ResourceStorageModeShared, nullptr);
		if (!m_window.buffer)
		{
			rsx_log.error("Metal 4: guest memory import failed (%llu bytes)", local_size);
			note_lost();
			return false;
		}

#ifndef NDEBUG
		// The import aliases the mirror; a driver that copied the range
		// would leave the GPU reading a stale snapshot while every guest write
		// went to the original pages.
		ensure(m_window.buffer->storageMode() == MTL::StorageModeShared);
		ensure(m_window.buffer->contents() == vm::g_sudo_addr + local_base);
#endif

		const u64 allocated_after = m_device->currentAllocatedSize();

		// The import's share of the driver's total, as the driver reports it.
		m_window_counted = allocated_after > allocated_before ? allocated_after - allocated_before : 0;

		rsx_log.notice("Metal 4: guest window accounting: allocated %llu before, %llu after a %llu byte import (%llu counted)",
			static_cast<unsigned long long>(allocated_before), static_cast<unsigned long long>(allocated_after),
			static_cast<unsigned long long>(local_size), static_cast<unsigned long long>(m_window_counted));

		m_window.base = local_base;
		m_window.length = local_size;
		m_window.gpu_address = m_window.buffer->gpuAddress();
		memory_ledger::get().charge(mem_class::guest_import, static_cast<s64>(local_size));
		return true;
	}

	bool device::system_memory_critical() const
	{
		return g_system_pressure_level.load(std::memory_order_acquire) >= 2;
	}

	rsx::problem_severity device::memory_load_severity(u64 live_bytes) const
	{
		// The one pressure policy: 70/85/95% of the working-set budget.  The
		// numerator is the live spans when the caller has them, because the
		// driver total also counts idle heap reservations that a trim has
		// emptied but not yet released.  The import stays in both numbers: it
		// is part of the driver's total and of its working-set limit.
		const u64 allocated = live_bytes ? live_bytes + m_window_counted : m_device->currentAllocatedSize();
		memory_ledger::get().set_driver_total(allocated);

		const pressure_level level = memory_ledger::level_for(allocated);
		return static_cast<rsx::problem_severity>(memory_ledger::severity_for(level));
	}

	bool device::can_allocate(u64 bytes) const
	{
		if (!m_device)
		{
			return false;
		}

		// The driver total, import included: the 95% cap mirrors the driver's
		// own working-set limit, and the import counts against that limit
		// whether this backend allocated it or not.  Subtracting it here
		// would raise the refusal threshold past the driver's limit and turn
		// graceful refusals into hard out-of-memory commit failures.
		// Measured on an A18 Pro (2026-12-11): the 4 GiB no-copy import is
		// counted in full (4294967296 bytes), leaving about a gigabyte under
		// the cap for everything else.  Counting it is correct; importing
		// only the ranges RSX can reach is the remaining lever.
		const u64 allocated = m_device->currentAllocatedSize();
		memory_ledger::get().set_driver_total(allocated);
		const u64 cap = memory_ledger::get().budget();
		return cap && allocated <= cap && bytes <= cap - allocated;
	}

	void device::fill_backend_config(rsx::backend_configuration& cfg) const
	{
		// Metal 4 has no multi-draw command, and nothing in the tree reads this flag
		// today (the VK and GL draw paths consult their own device query), so it
		// records the hardware fact rather than selecting a path.
		cfg.supports_multidraw = false;

		// The host sample count follows the video MSAA setting, so a 1-sample
		// target must not claim hardware MSAA or hardware A2C: the core would
		// then set ROP_MULTISAMPLED and declare a multisample texture against a
		// single-sample surface, and hardware A2C would be a silent no-op.  VK
		// and GL gate the same two flags.
		const bool host_multisampled = g_cfg.video.antialiasing_level != msaa_level::none;
		cfg.supports_hw_msaa = host_multisampled;
		cfg.supports_hw_a2c = host_multisampled;
		cfg.supports_hw_a2c_1spp = false; // unverified at 1 spp; GL disables it too
		cfg.supports_hw_a2one = true;
		cfg.supports_hw_instanced_rendering = true;
		cfg.supports_programmable_blending = true; // framebuffer fetch [[color(n)]]
		cfg.supports_normalized_barycentrics = true;
		// Metal validates `MTLViewport.znear/zfar` to [0,1] and has no unrestricted
		// depth range, so the general clip range is the shader zclip/depth-range
		// transform.
		cfg.supports_extended_depth_range = false;
		cfg.supports_framebufferless_rendering = true;
		// Every encoder in this backend is encoded on the slot's one command buffer
		// and its one queue, so there is no async path to advertise.  VK sets this
		// only when it really owns a second queue.
		cfg.supports_asynchronous_compute = false;

		// Metal has no logic-op state, so the ROP emulates it by reading the
		// destination colour through the framebuffer fetch the programmable-blend
		// path already owns.
		cfg.supports_native_logic_op = false;

		// The range hashes run on every draw and section lookup; Metal's
		// implementation cost is measured, so it takes the full forms.
		cfg.supports_full_range_vertex_fingerprint = true;
		cfg.supports_multilane_section_hash = true;

		// Forced-off on Metal 4 bring-up:
		cfg.supports_hw_renormalization = false; // Apple silicon is not NV silicon
		cfg.supports_passthrough_dma = false;    // no host-pointer device DMA
		// Metal's [[flat]] interpolant comes from the first vertex, while RSX takes
		// the last; the draw path rotates every primitive group so the two agree
		//.
		cfg.supports_last_provoking_vertex = true;
		// The vertex stage reads the query's visibility counter and discards the
		// primitive when it is zero, so the shared evaluation never has to drain the
		// GPU on the RSX thread.  The predicate slot is always bound (zcull's
		// all-ones word outside a conditional region).
		cfg.supports_hw_conditional_render = true;
		// The guest label is memory the CPU parser reads at the acquire.  A host
		// store at the release is visible to that read immediately, which is what
		// VK and GL do by default (VK:  with the setting off;
		// GL: its host DMA writer).  The GPU write is the opt-in path: it is
		// ordered against the work it releases, but the acquire must then wait
		// for the GPU to land the word, and that wait holds the FIFO reader
		// Honor the setting; do not force the cost on every run.
		cfg.supports_host_gpu_labels = !!g_cfg.video.host_label_synchronization;
	}
} // namespace mtl

#endif // RSX_ENABLE_METAL4
