#pragma once

#include "util/types.hpp"
#include "MTLAvailability.h"

#ifdef RSX_ENABLE_METAL4

#include <algorithm>
#include <cmath>
#include <mutex>

namespace mtl
{
	// The presentation contract for ProMotion and variable-refresh displays.
	// The display link supplies drawables at the guest flip rate; this controller
	// supplies the minimum hold duration for presentAfterMinimumDuration and
	// closes the loop on the drawable's presentedTime.  It never sleeps: the
	// display server owns the actual presentation time, and the controller only
	// nudges the hold duration when the measured cadence drifts.
	class present_pacer
	{
	public:
		struct stats
		{
			u64 samples = 0;
			f64 target_period = 0.0;
			f64 refresh_period = 0.0;
			f64 duration = 0.0;
			f64 last_interval = 0.0;
			f64 average_interval = 0.0;
		};

		void configure(f64 target_hz, f64 refresh_hz, bool enabled)
		{
			std::lock_guard lock(m_mutex);

			const bool next_enabled = enabled && target_hz > 0.0 && refresh_hz > 0.0;
			const f64 next_target_period = target_hz > 0.0 ? 1.0 / target_hz : 0.0;
			const f64 next_refresh_period = refresh_hz > 0.0 ? 1.0 / refresh_hz : 0.0;

			// The present path re-reads the vsync setting and display refresh every
			// frame.  An unchanged configuration must leave the adapted hold duration
			// and the measured history intact.
			if (m_configured && next_enabled == m_enabled && next_target_period == m_target_period &&
				next_refresh_period == m_refresh_period)
			{
				return;
			}

			m_configured = true;
			m_enabled = next_enabled;
			m_target_period = next_target_period;
			m_refresh_period = next_refresh_period;
			m_last_presented = 0.0;
			m_last_interval = 0.0;
			m_average_interval = 0.0;
			m_samples = 0;

			if (!m_enabled)
			{
				m_duration = 0.0;
				return;
			}

			// Hold just under the target period so a frame that arrives on the
			// display-link tick still lands on the intended refresh boundary.  The
			// margin is a quarter of one panel refresh, which keeps 30 fps on a
			// 120 Hz panel at four refreshes instead of slipping to three or five.
			const f64 min_duration = max_duration_floor();
			const f64 max_duration = max_duration_ceiling();
			m_duration = std::clamp(m_target_period - m_refresh_period * 0.25, min_duration, max_duration);
		}

		bool active() const
		{
			std::lock_guard lock(m_mutex);
			return m_enabled;
		}

		f64 minimum_duration() const
		{
			std::lock_guard lock(m_mutex);
			return m_enabled ? m_duration : 0.0;
		}

		// Called from the drawable's presented handler with the absolute
		// CFTimeInterval reported by MTLDrawable.presentedTime.
		void observe_presented(f64 presented_time)
		{
			if (!(presented_time > 0.0))
			{
				return;
			}

			std::lock_guard lock(m_mutex);

			if (!m_enabled)
			{
				return;
			}

			if (m_last_presented > 0.0)
			{
				const f64 interval = presented_time - m_last_presented;

				if (interval > 0.0)
				{
					m_last_interval = interval;
					m_average_interval = m_samples ? (m_average_interval * 0.9 + interval * 0.1) : interval;
					++m_samples;

					const f64 min_duration = max_duration_floor();
					const f64 max_duration = max_duration_ceiling();

					if (interval < m_target_period - m_refresh_period * 0.5)
					{
						// The display is showing frames faster than the guest rate.
						// Hold them longer.
						m_duration = std::min(max_duration, m_duration + m_refresh_period * 0.125);
					}
					else if (interval > m_target_period + m_refresh_period * 0.5)
					{
						// A frame missed its slot.  Give the next one a little more
						// margin instead of holding it past another refresh.
						m_duration = std::max(min_duration, m_duration - m_refresh_period * 0.125);
					}
				}
			}

			m_last_presented = presented_time;
		}

		stats snapshot() const
		{
			std::lock_guard lock(m_mutex);
			stats result;
			result.samples = m_samples;
			result.target_period = m_target_period;
			result.refresh_period = m_refresh_period;
			result.duration = m_duration;
			result.last_interval = m_last_interval;
			result.average_interval = m_average_interval;
			return result;
		}

	private:
		f64 max_duration_floor() const
		{
			return std::max(m_refresh_period * 0.5, m_target_period - m_refresh_period * 0.5);
		}

		f64 max_duration_ceiling() const
		{
			// Keep a small margin below the exact period: an exact tie with the
			// next refresh can slip a whole refresh on some displays.
			return std::max(max_duration_floor(), m_target_period - m_refresh_period * 0.125);
		}

		mutable std::mutex m_mutex;
		bool m_configured = false;
		bool m_enabled = false;
		f64 m_target_period = 0.0;
		f64 m_refresh_period = 0.0;
		f64 m_duration = 0.0;
		f64 m_last_presented = 0.0;
		f64 m_last_interval = 0.0;
		f64 m_average_interval = 0.0;
		u64 m_samples = 0;
	};
} // namespace mtl

#endif // RSX_ENABLE_METAL4
