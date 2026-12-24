// The deferred flush queue.  A guest write into a range the texture cache
// owns faults on the protected page, and the guest bytes are canonical, so the
// dirty sections must reach guest memory before the faulting instruction is
// retried.  The fault runs on the guest thread and the flush needs an encoder,
// so the faulting thread posts the request, raises the backend interrupt and
// waits.
//
// The wait is not an optimisation: the page keeps its protection until the flush
// completes, so a request that is never drained leaves the guest faulting on the
// same instruction forever.
//
// The type is a nested type of the renderer (it is private to the backend), but
// its definition has to be visible to both units that touch it: the draw path
// posts a request, the sync path drains it.
#pragma once

#include "MTLDevice.h"

#ifdef RSX_ENABLE_METAL4

// metal-cpp is reached before the renderer header here; that header carries
// the class this type nests in.
#include "MTLGSRender.h"
#include "MTLTextureCache.h"

#include "Emu/System.h"
#include "MTLTimeline.h"

#include "util/logs.hpp"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <list>
#include <mutex>
#include <thread>

namespace mtl
{
	// What happened to a queued flush.  A word rather than a bool so the wait
	// engine can block on it, and a status rather than a bool because the two
	// ways it can finish are not the same answer to the faulting thread: one
	// says the guest bytes are in memory, the other says they never will be.
	enum class request_status : u32
	{
		pending = 0,  // nothing has serviced it yet
		serviced = 1, // the flush ran and the guest bytes are canonical
		abandoned = 2 // no frame could open, so nothing was recorded
	};

	enum class flush_wait_result : u8
	{
		serviced,    // the flush ran
		abandoned,   // the RSX thread answered, but could not flush
		interrupted  // device loss or emulator stop ended the wait
	};

	// The wait and contention policy for one deferred flush.  The common case
	// completes within microseconds, so spin briefly first; after that block on
	// the serviced flag through the shared bounded wait, in two-second slices.
	// A lost device never services the request, and a stopping emulator must
	// not leave the guest thread asleep, so either ends the wait.  The stop
	// condition is injected so a test can cover every path without touching
	// the global emulator state.
	template <typename StopPredicate>
	flush_wait_result wait_for_flush_request(
		atomic_t<u32>& processed, usz section_count, const std::atomic<bool>& lost, const StopPredicate& stopped)
	{
		for (u32 spin = 0; spin < 4096 && processed.load() == static_cast<u32>(request_status::pending); ++spin)
		{
			if (lost.load(std::memory_order_relaxed) || stopped())
			{
				return flush_wait_result::interrupted;
			}

			utils::pause();
		}

		if (processed.load() == static_cast<u32>(request_status::pending))
		{
			const wait_backend backend{[&processed]
				{
					return processed.load() != static_cast<u32>(request_status::pending) ? 1u : 0u;
				},
				[&processed](u64, u64 timeout_ms)
				{
					processed.wait(0, atomic_wait_timeout{timeout_ms * 1'000'000});
				},
				[&lost]
				{
					return lost.load(std::memory_order_relaxed);
				},
				[&stopped]
				{
					return stopped();
				},
				[]
				{
					return std::chrono::steady_clock::now();
				},
				nullptr};

			u32 timeouts = 0;
			u32 escalations = 0;
			const auto wait_start = std::chrono::steady_clock::now();
			constexpr u32 escalation_seconds[] = {10, 30, 60};

			while (true)
			{
				switch (wait_for_value(backend, 1, 2))
				{
				case wait_status::signaled: break;

				case wait_status::lost:
				case wait_status::stopped: return flush_wait_result::interrupted;

				case wait_status::timeout:
				{
					// Only loss or emulator stop ends the wait; a merely slow
					// service renews the slice.  A request that is never drained
					// leaves the guest thread asleep with no line saying so, so the
					// wait escalates on the same 10/30/60 s schedule as the commit
					// waits instead of renewing in silence.
					++timeouts;

					const f64 elapsed = std::chrono::duration<f64>(std::chrono::steady_clock::now() - wait_start).count();
					const u32 limit = static_cast<u32>(std::min<f64>(elapsed, 3600.0));

					while (escalations < std::size(escalation_seconds) && limit >= escalation_seconds[escalations])
					{
						rsx_log.warning("Metal 4: a texture flush has waited %u s for the RSX thread (%u sections, %u slices)",
							escalation_seconds[escalations], static_cast<u32>(section_count), timeouts);
						++escalations;
					}

					continue;
				}
				}

				break;
			}
		}

		return processed.load() == static_cast<u32>(request_status::serviced) ? flush_wait_result::serviced : flush_wait_result::abandoned;
	}

	struct MTLGSRender::flush_queue
	{
		using request_status = mtl::request_status;

		struct request
		{
			texture_cache::thrashed_set sections;
			bool invalidate_samplers = false;

			// Both flags cross threads, so both are atomic; `received` is read
			// under the queue lock and was a data race as a plain volatile.
			// `processed` is a word rather than a bool so the wait engine can
			// block on it and wake the instant the RSX thread services the
			// request: the engine's wait needs a 4-byte value.
			atomic_t<u32> processed = static_cast<u32>(request_status::pending);
			atomic_t<bool> received = false;

			// Wait for the RSX thread to service the flush.
			//
			// True only when the flush actually ran.  A request the RSX thread
			// abandoned because no frame could open is not a success: the guest
			// bytes are not in memory, and the caller has to know that rather
			// than retry an access over data the GPU still owns.
			bool producer_wait(const std::atomic<bool>& lost)
			{
				const flush_wait_result result =
					wait_for_flush_request(processed, sections.sections_to_flush.size(), lost, [] { return Emu.IsStopped(); });

				if (result == flush_wait_result::interrupted)
				{
					return false;
				}

				received.store(true);
				return result == flush_wait_result::serviced;
			}
		};

		std::list<request> pending;
		// Mirrors pending.size() so the wait spin can test for work without taking
		// the queue lock on every iteration.
		atomic_t<u32> pending_count{0};
		std::mutex guard;
	};
} // namespace mtl

#endif // RSX_ENABLE_METAL4
