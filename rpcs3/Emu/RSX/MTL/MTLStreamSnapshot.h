// The promoted vertex-stream snapshots.  A repeated draw whose guest bytes do
// not change is served from a stable copy instead of the per-frame ring, so its
// guest range needs no reservation and no second copy.  The state rules live in
// the policy header; this file holds the device-facing cache that owns them.
#pragma once

#include "MTLStreamSnapshotPolicy.h"

#ifdef RSX_ENABLE_METAL4

#include <memory>

namespace mtl
{
	class resource_manager;
	class stream_snapshot_metal_backend;

	// One cache per renderer.  The device objects it owns and the page holds it
	// takes are released only on the renderer thread; the write-invalidation
	// entry point is safe to call from a guest fault thread.
	class stream_snapshot_cache
	{
	public:
		stream_snapshot_cache();
		~stream_snapshot_cache();

		stream_snapshot_cache(const stream_snapshot_cache&) = delete;
		stream_snapshot_cache& operator=(const stream_snapshot_cache&) = delete;

		void init(resource_manager& resources, u64 recommended_working_set);
		void shutdown();

		void set_enabled(bool enabled);
		bool enabled() const;

		// Advance the cache's own frame clock and free the storage the previous
		// frame put on the deferred list.
		void begin_frame(u64 frame);

		// A valid hit names the storage to bind; a miss leaves the ring in use.
		stream_snapshot_lookup lookup(const stream_snapshot_key& key);

		// Record one frame's sighting of a key and promote it when the policy
		// says so.  Runs on the renderer thread.
		stream_snapshot_observation observe(const stream_snapshot_key& key);

		// Clear every snapshot that covers the faulting page and report whether
		// the page is writable again.  Safe from a guest fault thread.
		bool invalidate_write_address(u32 address);

		// Clear every snapshot that overlaps the range.  A faulting range is
		// preserved so its pages are not handed to mprotect.
		bool invalidate_range(const utils::address_range32& range, bool preserve_fault_range);

		stream_snapshot_counters counters() const;

	private:
		std::unique_ptr<stream_snapshot_metal_backend> m_backend;
		std::unique_ptr<stream_snapshot_core> m_core;
	};
} // namespace mtl

#endif // RSX_ENABLE_METAL4
