#pragma once

#include "MTLDevice.h"
#include "Emu/system_config.h"

#ifdef RSX_ENABLE_METAL4

#include <array>
#include <atomic>

namespace mtl
{
	// The backend's own counters.  They are deliberately plain atomics: the
	// RSX thread increments and reads them, the diagnostics log prints them once
	// per second, and the performance overlay can show them without a lock.
	// One process-wide instance lives for the process; reset() clears it at run
	// start, so it has no dependency on any renderer or device lifetime.
	//
	// A counter is only added when a single site owns it, so a value means the
	// same thing in every run.  Counters that would need a hot-path branch to
	// update are not here: the encoder and commit counts already carry that
	// information.
	struct stats
	{
		std::atomic<u64> render_encoders{0};
		std::atomic<u64> compute_encoders{0};
		std::atomic<u64> commits{0};
		// Where the commits came from.  A pool wait means the slot hit the
		// command-buffer cap mid-frame; a readback commit splits the frame for a
		// copy a guest read waits on; a hint commit is the deadline-coalesced
		// request a ZCULL sync raises.
		std::atomic<u64> pool_waits{0};
		std::atomic<u64> readback_commits{0};
		std::atomic<u64> hint_commits{0};
		// Guest faults serviced by the deferred path (the fault could not
		// flush on the faulting thread) and texture read-backs a guest read
		// waited on.  A read-back count that grows without a new target means the
		// same section is being re-read every frame.
		std::atomic<u64> deferred_faults{0};
		std::atomic<u64> readbacks{0};
		std::atomic<u64> gpu_waits{0};
		// A bounded wait slice expired while the timeline could still advance.
		// A growing count is a slow GPU or a stuck drawable, not a lost device.
		std::atomic<u64> long_waits{0};
		std::atomic<u64> wait_microseconds{0};
		std::atomic<u64> pass_restarts{0};
		// A measurement run has a target of zero pass restarts.  Any restart is
		// counted here so the stats line names the failed run.
		std::atomic<u64> pass_restart_failures{0};
		// Why a draw opened a new render pass instead of joining the open one.
		// The six causes are the ones the colour-attachment-mapping work can
		// reduce: a colour subset, a different target set, a depth change, an
		// upload or copy encoder that closed the pass, a readback, and a sampled
		// attachment (the feedback-loop copy).  If the colour subset count is
		// significant, the pass can open with the union of colour targets so
		// subset switches stop breaking the pass.
		std::atomic<u64> pass_breaks_color_subset{0};
		std::atomic<u64> pass_breaks_new_target{0};
		std::atomic<u64> pass_breaks_depth{0};
		std::atomic<u64> pass_breaks_upload{0};
		std::atomic<u64> pass_breaks_readback{0};
		std::atomic<u64> pass_breaks_feedback{0};
		// Total per-pass GPU time from the MTL4CounterHeap timestamps, accumulated
		// on the RSX thread when a completed frame slot is recycled.  A zero
		// sample count means the timestamps were off for this run.
		std::atomic<u64> gpu_pass_time_ns{0};
		std::atomic<u64> gpu_pass_samples{0};
		std::atomic<u64> draws_skipped{0};
		std::atomic<u64> ring_drops{0};
		std::atomic<u64> draws_skipped_compiling{0};
		std::atomic<u64> interpreter_draws{0};
		std::atomic<u64> interpreter_refusals{0};
		std::atomic<u64> latched_failures{0};
		std::atomic<u64> upload_bytes{0};
		// Upload-ring bytes by allocation tag ([texture, surface, clear,
		// convert]).  The split is what attributes a heavy frame.
		std::array<std::atomic<u64>, 4> upload_tag_bytes{};
		std::atomic<u64> readback_bytes{0};
		// The per-draw CPU work a release build can count without the
		// diagnostics: ring fills, encoder-state applications and argument-table
		// binds.  These are the three costs the target names.
		std::atomic<u64> env_uploads{0};
		std::atomic<u64> state_sets{0};
		std::atomic<u64> table_binds{0};
		std::atomic<u64> memory_pressure_events{0};
		std::atomic<u64> section_evictions{0};
		std::atomic<u64> surfaces_freed{0};
		// Guest mapping imports dropped by the LRU cap.  A non-zero value
		// means a title mapped more concurrent ranges than the cap, and the reads
		// that fall back to the window may see the stale-page limitation.
		std::atomic<u64> guest_import_evictions{0};
		// Format-table misses.  They are recoverable (the lookup substitutes
		// BGRA8), so the log line is bounded and the count is what tells a release
		// run that a title is sampling a layout the backend does not know.
		std::atomic<u64> unknown_surface_formats{0};
		std::atomic<u64> unknown_texture_formats{0};
		// Promoted vertex-stream snapshots: a hit served a draw without a ring
		// reservation, a promotion copied a new stable span, and an invalidation
		// dropped one after a guest write.  All zero on the default ring path.
		std::atomic<u64> stream_snapshot_hits{0};
		std::atomic<u64> stream_snapshot_misses{0};
		std::atomic<u64> stream_snapshot_promotions{0};
		std::atomic<u64> stream_snapshot_copies{0};
		std::atomic<u64> stream_snapshot_invalidations{0};
		std::atomic<u64> stream_snapshot_evictions{0};
		std::atomic<u64> stream_snapshot_demotions{0};

		static stats& get()
		{
			static stats instance;
			return instance;
		}

		void reset()
		{
			for (std::atomic<u64>* counter : {&render_encoders, &compute_encoders, &commits, &gpu_waits, &long_waits, &wait_microseconds,
					 &pass_restarts, &pass_restart_failures, &draws_skipped, &ring_drops, &draws_skipped_compiling, &interpreter_draws,
					 &interpreter_refusals, &latched_failures, &upload_bytes, &readback_bytes, &memory_pressure_events, &section_evictions,
					 &surfaces_freed, &guest_import_evictions, &unknown_surface_formats, &unknown_texture_formats, &env_uploads,
					 &stream_snapshot_hits, &stream_snapshot_misses, &stream_snapshot_promotions, &stream_snapshot_copies,
					 &stream_snapshot_invalidations, &stream_snapshot_evictions, &stream_snapshot_demotions,
					 &state_sets, &table_binds, &pool_waits, &readback_commits, &hint_commits, &deferred_faults, &readbacks,
					 &pass_breaks_color_subset, &pass_breaks_new_target, &pass_breaks_depth, &pass_breaks_upload, &pass_breaks_readback,
					 &pass_breaks_feedback, &gpu_pass_time_ns, &gpu_pass_samples})
			{
				counter->store(0, std::memory_order_relaxed);
			}

			for (auto& counter : upload_tag_bytes)
			{
				counter.store(0, std::memory_order_relaxed);
			}
		}
	};

	// The performance overlay's High detail level owns the backend's
	// diagnostics logging.  The default Medium level leaves it off.
	inline bool diagnostics_enabled()
	{
		return g_cfg.video.perf_overlay.enabled && g_cfg.video.perf_overlay.level >= detail_level::high;
	}

	// GPU capture.  `frame` is compared with the frame counter; a matching
	// frame is captured into a GPUTrace document under the cache directory when
	// Metal Capture is enabled in the app's Info.plist.
	// `RPCS3_MTL_CAPTURE=<frame>` pins a capture to that frame; enabling
	// RenderDoc Compatibility or pressing the screenshot key arms the next
	// presented frame instead.
	// EXCISE-BEGIN mtl-gpu-capture
	// Arm a capture for the next presented frame, used by the screenshot key so
	// a user can take a GPU trace on demand without restarting with an env var.
	void capture_request_next_frame();
	void capture_begin_frame(u64 frame, MTL::Device* device, MTL4::CommandQueue* queue);
	void capture_end_frame(u64 frame);
	bool capture_active();
	// EXCISE-END mtl-gpu-capture
} // namespace mtl

#endif // RSX_ENABLE_METAL4
