#pragma once

#include "util/types.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// Executed PPU block-length histogram (Review XII C2-1).
//
// C2-2 (loop-first regions) earns its cost only if most dynamic guest
// instructions run inside regions long enough to benefit.  When the histogram
// is enabled the translator emits one call to note() in each translated block
// prologue with the block's guest instruction count, and the stop report prints
// one summary line.  The switch is the RPCS3_PPU_REGION_HIST environment
// variable; it is off by default and becomes part of the PPU object cache key,
// so an instrumented object never collides with a shipping one.
namespace ppu_region_length
{
	// Bucket upper bounds, in guest instructions.  The boundaries bracket the
	// 32- and 40-instruction region thresholds the static analysis argued around.
	inline constexpr std::array<u32, 10> bucket_bounds{ 4, 8, 16, 32, 48, 64, 96, 128, 256, 0xffffffffu };
	inline constexpr u32 bucket_count = static_cast<u32>(bucket_bounds.size());

	inline std::array<std::atomic<u64>, bucket_count>& bucket_events()
	{
		static std::array<std::atomic<u64>, bucket_count> value{};
		return value;
	}

	inline std::array<std::atomic<u64>, bucket_count>& bucket_instructions()
	{
		static std::array<std::atomic<u64>, bucket_count> value{};
		return value;
	}

	inline std::atomic<u64>& events()
	{
		static std::atomic<u64> value{ 0 };
		return value;
	}

	inline std::atomic<u64>& instructions()
	{
		static std::atomic<u64> value{ 0 };
		return value;
	}

	inline bool enabled()
	{
		static const bool value = []
		{
			const char* text = std::getenv("RPCS3_PPU_REGION_HIST");
			return text && text[0] && std::strcmp(text, "0") != 0;
		}();

		return value;
	}

	inline u32 bucket_of(u32 count)
	{
		for (u32 index = 0; index < bucket_count; ++index)
		{
			if (count <= bucket_bounds[index])
			{
				return index;
			}
		}

		return bucket_count - 1;
	}

	// Called from generated PPU block prologues.  `count` is a compile-time
	// constant, so the call carries no runtime state.
	inline void note(u32 count)
	{
		const u32 bucket = bucket_of(count);
		events().fetch_add(1, std::memory_order_relaxed);
		instructions().fetch_add(count, std::memory_order_relaxed);
		bucket_events()[bucket].fetch_add(1, std::memory_order_relaxed);
		bucket_instructions()[bucket].fetch_add(count, std::memory_order_relaxed);
	}

	// One-line summary for the stop report.  Empty when nothing was recorded.
	inline std::string summary()
	{
		const u64 total_events = events().load(std::memory_order_relaxed);

		if (!total_events)
		{
			return {};
		}

		const u64 total_instructions = instructions().load(std::memory_order_relaxed);
		std::string text = "PPU executed block-length histogram (guest instructions per block, by execution):";

		for (u32 index = 0; index < bucket_count; ++index)
		{
			const u64 count = bucket_events()[index].load(std::memory_order_relaxed);

			if (!count)
			{
				continue;
			}

			char part[96] = {};

			if (bucket_bounds[index] == 0xffffffffu)
			{
				std::snprintf(part, sizeof(part), " >%u:%llu", bucket_bounds[index - 1], static_cast<unsigned long long>(count));
			}
			else if (index == 0)
			{
				std::snprintf(part, sizeof(part), " <=%u:%llu", bucket_bounds[index], static_cast<unsigned long long>(count));
			}
			else
			{
				std::snprintf(part, sizeof(part), " %u-%u:%llu", bucket_bounds[index - 1] + 1, bucket_bounds[index],
					static_cast<unsigned long long>(count));
			}

			text += part;
		}

		// Share of dynamic instructions inside blocks of at least 32 instructions:
		// the static analysis said only those could pay for loop-first regions.
		u64 long_instructions = 0;

		for (u32 index = 0; index < bucket_count; ++index)
		{
			if (bucket_bounds[index] >= 32)
			{
				long_instructions += bucket_instructions()[index].load(std::memory_order_relaxed);
			}
		}

		char tail[160] = {};
		std::snprintf(tail, sizeof(tail), "; events %llu, instructions %llu, at least 32 instructions %.1f%%",
			static_cast<unsigned long long>(total_events), static_cast<unsigned long long>(total_instructions),
			total_instructions ? static_cast<f64>(long_instructions) * 100.0 / static_cast<f64>(total_instructions) : 0.0);
		text += tail;

		return text;
	}

	inline void reset()
	{
		events().store(0, std::memory_order_relaxed);
		instructions().store(0, std::memory_order_relaxed);

		for (u32 index = 0; index < bucket_count; ++index)
		{
			bucket_events()[index].store(0, std::memory_order_relaxed);
			bucket_instructions()[index].store(0, std::memory_order_relaxed);
		}
	}
} // namespace ppu_region_length
