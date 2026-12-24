#pragma once

// The backend's completion timeline.
//
// Metal signals one monotone value per commit on a shared event.  Every
// CPU-visible dependency -- a label the guest waits on, a query result, a
// readback, a present handover -- is a value the CPU must observe before it may
// proceed.  This header holds the policy, not the event: the wait backend and
// the clock are injected, so the signal/loss/deadline rules are unit-testable
// without a device.  command_recorder supplies the MTLSharedEvent in production.
//
// Keeping the rules here removes the ad-hoc deadline and spin loops from the
// recorder: there is one bounded wait, and one pending-commit queue that says
// whether a commit was requested and when its deadline expires.

#include "util/types.hpp"

#include <algorithm>
#include <chrono>
#include <functional>
#include <utility>
#include <vector>

namespace mtl
{
	enum class wait_status
	{
		signaled, // the value was reached
		lost,     // the device was declared lost before it could be
		stopped,  // the emulator is stopping
		timeout,  // the caller's bounded deadline expired
	};

	// Why a recorder waits.  A frame or read-back wait gives up when the
	// emulator stops, so a guest blocked on the GPU cannot hold the stop.  A
	// teardown wait runs during the stop and must finish its drain, bounded
	// only by its own deadline.
	enum class wait_purpose : u8
	{
		frame,
		teardown,
	};

	// The stop predicate a wait of this purpose uses.  Empty means the wait
	// ignores the emulator state.
	std::function<bool()> stop_predicate_for(wait_purpose purpose);

	struct wait_backend
	{
		// The value the GPU has signalled so far.
		std::function<u64()> signaled;
		// Block until `value` is signalled or `timeout_ms` elapses.  The caller
		// slices the timeout so a loss or the overall deadline is observed.
		std::function<void(u64 value, u64 timeout_ms)> wait_until;
		// True once the device cannot make progress.
		std::function<bool()> lost;
		// True once the emulator is stopping; the wait gives up.  Optional.
		std::function<bool()> stopped;
		// The monotone clock the deadline is measured against.
		std::function<std::chrono::steady_clock::time_point()> now;
		// Work the owner wants run between slices (the RSX thread drains the
		// commit-feedback mailbox, so a fault that arrives during this wait is
		// acted on at once and can end it, instead of the driver's thread
		// touching recorder state).  Optional.
		std::function<void()> poll;
	};

	// Wait for `value` with a bounded deadline.  This is the only place the RSX
	// thread may block on the GPU, so the loss check and the deadline live here.
	// A normal commit wakes the wait as soon as the event is signalled.  The
	// deadline is clamped to at least one second, and the wait blocks in
	// two-millisecond slices so device loss and emulator stop are observed
	// promptly instead of after the whole deadline.
	inline wait_status wait_for_value(const wait_backend& backend, u64 value, u32 timeout_seconds)
	{
		const auto deadline = backend.now() + std::chrono::seconds(std::max<u32>(timeout_seconds, 1u));

		while (backend.signaled() < value)
		{
			if (backend.poll)
			{
				backend.poll();
			}

			if (backend.lost())
			{
				return wait_status::lost;
			}

			if (backend.stopped && backend.stopped())
			{
				return wait_status::stopped;
			}

			const auto now = backend.now();

			if (now >= deadline)
			{
				return wait_status::timeout;
			}

			const u64 remaining_ms = static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
			backend.wait_until(value, std::min<u64>(remaining_ms, 2));
		}

		return wait_status::signaled;
	}

	// Feedback stamped with the epoch of the queue its commit went to is
	// current only while that epoch is the recorder's.  Feedback from an
	// older epoch belongs to a queue recovery already replaced and must not
	// classify as a new fault.
	inline bool feedback_from_current_epoch(u32 record_epoch, u32 current_epoch)
	{
		return record_epoch == current_epoch;
	}

	// Queue-recovery budget: more than three recoveries inside ten seconds
	// exhausts it, and the caller declares the device lost instead of
	// rebuilding queues forever.  A queue wedged that often is ignored by
	// the driver after two or three hangs, so rebuilding stops helping.
	class recovery_budget
	{
	public:
		// Record one recovery at `now`.  True when the budget is exhausted:
		// this was more than the third recovery inside the window.
		bool note(std::chrono::steady_clock::time_point now)
		{
			if (!m_first_set || now - m_first > std::chrono::seconds(10))
			{
				m_first = now;
				m_first_set = true;
				m_count = 0;
			}

			return ++m_count > 3;
		}

		u32 count() const
		{
			return m_count;
		}

	private:
		std::chrono::steady_clock::time_point m_first{};
		bool m_first_set = false;
		u32 m_count = 0;
	};

	// Whether a hang repeats an earlier one closely enough that its queue
	// must be treated as ignoring submissions.  A single hang kills one
	// commit and the queue accepts work again, so it is kept and only the
	// frame dropped; the driver stops accepting work only after repeated
	// hangs, so a second hang inside the window rebuilds the queue instead.
	inline bool hang_is_a_repeat(u64 previous_ns, u64 now_ns, u64 window_ns)
	{
		return previous_ns && now_ns > previous_ns && (now_ns - previous_ns) < window_ns;
	}

	// The CPU-visible pending-commit queue.  A request names the value the open
	// commit will signal and an optional deadline by which a parked FIFO must
	// commit it.  A request with no deadline is due at the next opportunity,
	// because it comes from a caller that is about to wait on the value.
	class dependency_timeline
	{
	public:
		using clock = std::chrono::steady_clock;

		// Ask for a commit at `value`, at most once.  A deferred boundary commit
		// and a sync hint are the same request, so registering it again only
		// tightens the deadline and never adds an entry.  Idempotent, so a caller
		// need not remember whether it already asked.
		void request_commit(u64 value, clock::time_point due = {})
		{
			// A value of zero has no commit to wait for.
			if (!value)
			{
				return;
			}

			for (entry& e : m_entries)
			{
				if (e.value == value)
				{
					// A request with no deadline is serviced at the next
					// opportunity, so it is already the tightest deadline.  A
					// later one is taken only when it is earlier than the one
					// already recorded.
					if (due == clock::time_point{} || (e.due != clock::time_point{} && due < e.due))
					{
						e.due = due;
					}

					return;
				}
			}

			m_entries.push_back(entry{value, due});
		}

		bool pending() const
		{
			return !m_entries.empty();
		}

		// The earliest deadline a pending request carries.  A request with no
		// deadline reads as "now": it is due at the next service.  With nothing
		// pending this is the default time point.
		clock::time_point next_due() const
		{
			clock::time_point due{};
			bool first = true;

			for (const entry& e : m_entries)
			{
				if (e.due == clock::time_point{})
				{
					return clock::time_point{};
				}

				if (first || e.due < due)
				{
					due = e.due;
					first = false;
				}
			}

			return due;
		}

		// True when the caller must service the queue now instead of waiting for
		// a natural boundary.  A request with no deadline is due immediately.
		bool overdue(clock::time_point now) const
		{
			if (!pending())
			{
				return false;
			}

			const clock::time_point due = next_due();
			return due == clock::time_point{} || now >= due;
		}

		// The smallest outstanding value, or zero when nothing is pending.
		u64 next_value() const
		{
			u64 value = 0;

			for (const entry& e : m_entries)
			{
				if (!value || e.value < value)
				{
					value = e.value;
				}
			}

			return value;
		}

		// Drop every request (the commit that served them was submitted, or
		// device loss/shutdown).
		void clear()
		{
			m_entries.clear();
		}

		usz size() const
		{
			return m_entries.size();
		}

	private:
		struct entry
		{
			u64 value;
			clock::time_point due;
		};

		std::vector<entry> m_entries;
	};
} // namespace mtl
