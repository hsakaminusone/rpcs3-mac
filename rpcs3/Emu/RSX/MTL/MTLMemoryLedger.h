#pragma once

#include "util/types.hpp"

#include <algorithm>
#include <array>
#include <atomic>

namespace mtl
{
	// What a byte of Metal allocation is for.  One class per owner, so a
	// screenshot of the totals answers where the backend's memory went without
	// guessing from the driver's single currentAllocatedSize().
	enum class mem_class : u8
	{
		guest_import,
		heap_private,
		heap_shared,
		transient,
		upload_ring,
		spill,
		readback,
		present,
		shader_text,
		library,
		archive,
		stream_snapshot,
		count
	};

	inline constexpr usz mem_class_count = static_cast<usz>(mem_class::count);

	inline const char* mem_class_name(mem_class type)
	{
		switch (type)
		{
		case mem_class::guest_import: return "guest-import";
		case mem_class::heap_private: return "heap-private";
		case mem_class::heap_shared: return "heap-shared";
		case mem_class::transient: return "transient";
		case mem_class::upload_ring: return "upload-ring";
		case mem_class::spill: return "spill";
		case mem_class::readback: return "readback";
		case mem_class::present: return "present";
		case mem_class::shader_text: return "shader-text";
		case mem_class::library: return "library";
		case mem_class::archive: return "archive";
		case mem_class::stream_snapshot: return "stream-snapshot";
		case mem_class::count: break;
		}

		return "unknown";
	}

	// One pressure policy, in bands of the recommended working set.  The bands
	// are decisions, not measurements: a caller reads the level once per frame
	// and picks the row, instead of inventing a threshold at each allocation
	// site.  The refuse band starts exactly where can_allocate() refuses.
	enum class pressure_level : u8
	{
		normal,  // below 70%: nothing is reclaimed
		trim,    // 70-85%: drop CPU-side caches the next draw can rebuild
		reclaim, // 85-95%: also return GPU-side scratch and shrink rings
		refuse   // above 95%: growth is refused
	};

	// The running account of what the backend has charged, by class.  The
	// driver total is sampled separately: the no-copy guest import may or may
	// not be counted by the driver, and idle heap reservations are counted
	// whether or not a sub-allocation is live.  A per-class total is therefore
	// what the backend owns, and the difference from the driver total is the
	// slack a trim can recover.
	class memory_ledger
	{
	public:
		static memory_ledger& get()
		{
			static memory_ledger instance;
			return instance;
		}

		// The device's recommendation and the last sampled driver total.  The
		// budget is 95% of the recommendation, the same cap can_allocate()
		// enforces.
		void set_limits(u64 recommended, u64 driver_total)
		{
			m_recommended.store(recommended, std::memory_order_relaxed);
			m_driver_total.store(driver_total, std::memory_order_relaxed);
		}

		void set_driver_total(u64 driver_total)
		{
			m_driver_total.store(driver_total, std::memory_order_relaxed);
		}

		// + on create, - on release.  Charged against the class the allocation
		// was made for; a release must carry the same class.
		void charge(mem_class type, s64 bytes)
		{
			if (!bytes || type >= mem_class::count)
			{
				return;
			}

			m_totals[static_cast<usz>(type)].fetch_add(bytes, std::memory_order_relaxed);
			m_charged.fetch_add(bytes, std::memory_order_relaxed);
		}

		s64 total(mem_class type) const
		{
			return m_totals[static_cast<usz>(type)].load(std::memory_order_relaxed);
		}

		s64 charged_total() const
		{
			return m_charged.load(std::memory_order_relaxed);
		}

		u64 driver_total() const
		{
			return m_driver_total.load(std::memory_order_relaxed);
		}

		u64 recommended() const
		{
			return m_recommended.load(std::memory_order_relaxed);
		}

		// 95% of the recommended working set: the hard cap growth is refused
		// against.  Zero when the device has not been seen yet.
		u64 budget() const
		{
			const u64 recommended = m_recommended.load(std::memory_order_relaxed);
			return recommended ? recommended * 95 / 100 : 0;
		}

		// The single policy.  The numerator is the driver total when it has
		// been sampled, because that is what the driver's limit enforces; the
		// charged total is the fallback for unit tests and early init.
		pressure_level level() const
		{
			return level_for(driver_total() ? driver_total() : static_cast<u64>(std::max<s64>(charged_total(), 0)));
		}

		static pressure_level level_for(u64 bytes)
		{
			const u64 recommended = get().recommended();

			if (!recommended)
			{
				return pressure_level::normal;
			}

			// Compare against the recommendation so the refuse band begins at
			// the budget can_allocate() enforces (95% of it).  Anything above
			// the recommendation is already past every band.
			if (bytes > recommended)
			{
				return pressure_level::refuse;
			}

			// Compare the scaled numerator instead of a rounded percentage, so
			// the boundary belongs to the upper band: exactly 70% is trim,
			// exactly 85% is reclaim and exactly 95% is still reclaim.  The
			// product fits u64 for any working set a Mac reports.
			const u64 scaled = bytes * 100;

			if (scaled < recommended * 70)
			{
				return pressure_level::normal;
			}

			if (scaled < recommended * 85)
			{
				return pressure_level::trim;
			}

			if (bytes <= recommended * 95 / 100)
			{
				return pressure_level::reclaim;
			}

			return pressure_level::refuse;
		}

		// The 70/85/95 bands mapped onto the shared trim scale.  A caller that
		// only has a severity (the shared cache interfaces) can still pick the
		// same row.
		static u8 severity_for(pressure_level level)
		{
			switch (level)
			{
			case pressure_level::normal: return 0;
			case pressure_level::trim: return 1;
			case pressure_level::reclaim: return 2;
			case pressure_level::refuse: return 3;
			}

			return 0;
		}

		// The shared cache caps use the same bands as the allocation policy.
		// A trim halves CPU-side scratch, reclaim keeps a quarter, and a refusal
		// band stops idle scratch from being retained at all.  Active entries are
		// never evicted by the budget; it only decides what an idle return may keep.
		static constexpr u64 cache_budget_for(u64 base, pressure_level level)
		{
			switch (level)
			{
			case pressure_level::normal: return base;
			case pressure_level::trim: return base / 2;
			case pressure_level::reclaim: return base / 4;
			case pressure_level::refuse: return 0;
			}

			return base;
		}

		// The same table for the shared cache interfaces, whose severity scale is
		// the four values returned by severity_for().
		static constexpr u64 cache_budget_for_severity(u64 base, u8 severity)
		{
			switch (severity)
			{
			case 0: return base;
			case 1: return base / 2;
			case 2: return base / 4;
			default: return 0;
			}
		}

		void reset()
		{
			for (auto& total : m_totals)
			{
				total.store(0, std::memory_order_relaxed);
			}

			m_charged.store(0, std::memory_order_relaxed);
			m_driver_total.store(0, std::memory_order_relaxed);
		}

	private:
		std::array<std::atomic<s64>, mem_class_count> m_totals{};
		std::atomic<s64> m_charged{0};
		std::atomic<u64> m_driver_total{0};
		std::atomic<u64> m_recommended{0};
	};
} // namespace mtl
