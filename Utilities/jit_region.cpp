#include "jit_region.h"

#include "util/asm.hpp"
#include "util/vm.hpp"

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace jit_region
{
	namespace
	{
		struct state
		{
			std::mutex mutex;
			u8* base = nullptr;
			usz total = 0;
			usz bump = 0;
			usz used = 0;
			u32 reservations = 0;
			std::unordered_map<usz, std::vector<u8*>> free_lists;
		};

		state& get()
		{
			static state s_state;
			return s_state;
		}

		u8* ensure_region(state& s)
		{
			if (s.base)
			{
				return s.base;
			}

			// One reserve for all JIT users.  Every child block is aligned to
			// 64 KiB by the fixed block sizes, so the base needs no extra gap.
			const usz total = runtime_bytes + global_runtime_bytes + module_block_bytes * module_block_count;

			void* ptr = utils::memory_reserve(total, nullptr, false, true);

			// The loader keeps the reservation for the whole process.  Retry a
			// few times because a transient collision at the hint-free address
			// is possible on some hosts.
			for (u32 attempt = 0; !ptr && attempt < 8; ++attempt)
			{
				ptr = utils::memory_reserve(total, nullptr, false, true);
			}

			if (!ptr)
			{
				return nullptr;
			}

			s.base = static_cast<u8*>(ptr);
			s.total = total;
			s.reservations = 1;
			return s.base;
		}
	}

	u8* reserve_block(usz size, usz alignment)
	{
		if (!size)
		{
			return nullptr;
		}

		alignment = std::max(alignment ? alignment : block_alignment, block_alignment);

		state& s = get();
		std::lock_guard lock(s.mutex);

		if (!ensure_region(s))
		{
			return nullptr;
		}

		// Fixed-size blocks (the runtime, the global runtime and each LLVM
		// module) are reused in place.  A release is only a free-list push;
		// pages keep their mapping and their published protection, and the
		// next owner commits the pages it needs.
		auto& free_list = s.free_lists[size];
		if (!free_list.empty())
		{
			u8* const block = free_list.back();
			free_list.pop_back();
			return block;
		}

		const usz aligned = utils::align(s.bump, alignment);

		if (aligned < s.bump || aligned + size < aligned || aligned + size > s.total)
		{
			return nullptr;
		}

		s.bump = aligned + size;
		s.used += size;
		return s.base + aligned;
	}

	void release_block(u8* base, usz size)
	{
		if (!base || !size)
		{
			return;
		}

		state& s = get();
		std::lock_guard lock(s.mutex);

		if (!s.base || base < s.base || base + size > s.base + s.total || size > s.total)
		{
			return;
		}

		// The reservation itself is never unmapped, so the process keeps one
		// MAP_JIT region.  A block returns through the free list and is reused
		// in place.
		s.free_lists[size].push_back(base);
	}

	usz reserved_bytes()
	{
		state& s = get();
		std::lock_guard lock(s.mutex);
		return ensure_region(s) ? s.total : 0;
	}

	usz used_bytes()
	{
		state& s = get();
		std::lock_guard lock(s.mutex);
		return s.used;
	}

	u32 reservation_count()
	{
		state& s = get();
		std::lock_guard lock(s.mutex);
		return s.reservations;
	}

	u8* base()
	{
		state& s = get();
		std::lock_guard lock(s.mutex);
		return ensure_region(s);
	}
}
