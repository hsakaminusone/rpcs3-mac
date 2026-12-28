#include "stdafx.h"

#include "Emu/RSX/RSXThread.h"
#include "Emu/system_config.h"
#include "Emu/RSX/Core/RSXRendererFactory.h"
#include "Utilities/address_range.h"
#include "util/fnv_hash.hpp"

#include "texture_cache_utils.h"
#include "texture_cache_helpers.h"
#include "texture_cache_blit_helpers.h"

namespace rsx
{
	constexpr u32 min_lockable_data_size = 4096; // Increasing this value has worse results even on systems with pages > 4k

	namespace helpers = rsx::texture_cache_helpers;

	namespace
	{
		// Per-host-page protection policy.  A partial host page starts out
		// protected like any other page; repeated false-sharing faults on the
		// page retire it to hash-on-use, which removes the fault cost at the
		// price of hashing the section on lookup.  The counters are cumulative
		// so a diagnostics run can see whether either policy is active.
		constexpr u32 page_policy_hash_on_use_bit = 1u << 31;
		constexpr u32 page_policy_fault_count_mask = 0xFFFFu;
		constexpr u32 page_policy_partial_count_shift = 16;
		constexpr u32 page_policy_partial_count_mask = 0x7FFFu;
		constexpr u32 false_share_fault_threshold = 16;

		struct host_page_policy_table
		{
			u64 page_size = 0;
			u64 page_shift = 0;
			u64 page_count = 0;
			std::unique_ptr<std::atomic<u32>[]> entries;
			std::atomic<u64> partial_sections{0};
			std::atomic<u64> false_share_faults{0};
			std::atomic<u64> hash_on_use_pages{0};

			host_page_policy_table()
			{
				page_size = static_cast<u64>(utils::get_page_size());
				page_shift = 0;
				for (u64 s = page_size; s > 1; s >>= 1)
				{
					++page_shift;
				}

				page_count = (1ull << 32) >> page_shift;
				entries = std::make_unique<std::atomic<u32>[]>(page_count);

				for (u64 i = 0; i < page_count; ++i)
				{
					entries[i].store(0, std::memory_order_relaxed);
				}
			}
		};

		host_page_policy_table& host_page_policy()
		{
			static host_page_policy_table table;
			return table;
		}

		u32 host_page_index(const host_page_policy_table& table, u32 address)
		{
			const u32 start = address & ~static_cast<u32>(table.page_size - 1);
			return static_cast<u32>(static_cast<u64>(start) >> table.page_shift);
		}

		bool page_is_hash_on_use(const host_page_policy_table& table, u32 address)
		{
			const u32 index = host_page_index(table, address);

			if (index >= table.page_count)
			{
				return false;
			}

			return (table.entries[index].load(std::memory_order_acquire) & page_policy_hash_on_use_bit) != 0;
		}

		void note_partial_page(host_page_policy_table& table, u32 address)
		{
			const u32 index = host_page_index(table, address);

			if (index >= table.page_count)
			{
				return;
			}

			auto& entry = table.entries[index];
			u32 value = entry.load(std::memory_order_relaxed);

			for (;;)
			{
				const u32 partial = (value >> page_policy_partial_count_shift) & page_policy_partial_count_mask;

				if (partial == page_policy_partial_count_mask)
				{
					break;
				}

				const u32 next = value + (1u << page_policy_partial_count_shift);

				if (entry.compare_exchange_weak(value, next, std::memory_order_relaxed))
				{
					break;
				}
			}
		}

		void note_false_share_fault_impl(host_page_policy_table& table, u32 address)
		{
			const u32 index = host_page_index(table, address);

			if (index >= table.page_count)
			{
				return;
			}

			table.false_share_faults.fetch_add(1, std::memory_order_relaxed);

			auto& entry = table.entries[index];
			u32 value = entry.load(std::memory_order_relaxed);

			for (;;)
			{
				const u32 faults = value & page_policy_fault_count_mask;
				u32 next = value;

				if (faults < page_policy_fault_count_mask)
				{
					next = (value & ~page_policy_fault_count_mask) | (faults + 1);
				}

				if (faults + 1 >= false_share_fault_threshold)
				{
					next |= page_policy_hash_on_use_bit;
				}

				if (next == value)
				{
					break;
				}

				if (entry.compare_exchange_weak(value, next, std::memory_order_relaxed))
				{
					if (!(value & page_policy_hash_on_use_bit) && (next & page_policy_hash_on_use_bit))
					{
						table.hash_on_use_pages.fetch_add(1, std::memory_order_relaxed);
					}

					break;
				}
			}
		}

		// Whether a guest range covers whole host pages.
		template <typename Fn>
		void for_each_range_difference(const address_range32& a, const address_range32& b, Fn&& fn)
		{
			if (!a.valid())
			{
				return;
			}

			if (!b.valid() || !a.overlaps(b))
			{
				fn(a);
				return;
			}

			if (a.start < b.start)
			{
				const u32 end = std::min(a.end, b.start - 1);
				if (a.start <= end)
				{
					fn(address_range32::start_end(a.start, end));
				}
			}

			if (a.end > b.end)
			{
				const u32 start = std::max(a.start, b.end + 1);
				if (start <= a.end)
				{
					fn(address_range32::start_end(start, a.end));
				}
			}
		}

		bool covers_host_pages(const address_range32& range)
		{
			if (!range.valid())
			{
				return false;
			}

			const u64 page = static_cast<u64>(utils::get_page_size());
			const u64 start = range.start;
			const u64 end = static_cast<u64>(range.end) + 1;

			return (start % page) == 0 && (end % page) == 0;
		}
	}

	page_protection_table& host_page_protection()
	{
		static page_protection_table table([](utils::address_range32 range, utils::protection prot)
		{
			ensure(range.is_page_range());
			rsx::mm_protect(vm::base(range.start), range.length(), prot);
		});

		return table;
	}

#ifdef TEXTURE_CACHE_DEBUG
	namespace
	{
		void sync_protection_checker(const address_range32& range)
		{
			if (!range.valid())
			{
				return;
			}

			const auto page_range = range.to_page_range();
			const u32 page_size = static_cast<u32>(utils::get_page_size());

			for (u64 address = page_range.start; address <= page_range.end; address += page_size)
			{
				const u32 page = static_cast<u32>(address);
				tex_cache_checker.set_protection(address_range32::start_length(page, page_size), host_page_protection().effective(page));
			}
		}
	}
#endif

	section_protection_counters get_section_protection_counters()
	{
		const auto& table = host_page_policy();

		return {
			.partial_sections = table.partial_sections.load(std::memory_order_relaxed),
			.false_share_faults = table.false_share_faults.load(std::memory_order_relaxed),
			.hash_on_use_pages = table.hash_on_use_pages.load(std::memory_order_relaxed),
		};
	}

	void reset_host_page_policy()
	{
		auto& table = host_page_policy();

		for (u64 index = 0; index < table.page_count; ++index)
		{
			table.entries[index].store(0, std::memory_order_relaxed);
		}

		table.partial_sections.store(0, std::memory_order_relaxed);
		table.false_share_faults.store(0, std::memory_order_relaxed);
		table.hash_on_use_pages.store(0, std::memory_order_relaxed);
	}

	void decay_host_page_policy(const std::function<bool(const address_range32&)>& page_in_use)
	{
		auto& table = host_page_policy();
		const u32 page_size = static_cast<u32>(table.page_size);

		for (u64 index = 0; index < table.page_count; ++index)
		{
			auto& entry = table.entries[index];
			u32 value = entry.load(std::memory_order_relaxed);

			if (value == 0)
			{
				continue;
			}

			for (;;)
			{
				const u32 faults = value & page_policy_fault_count_mask;
				const u32 faults_after = faults >> 1;
				u32 next = (value & ~page_policy_fault_count_mask) | faults_after;
				bool return_to_protection = false;

				if ((value & page_policy_hash_on_use_bit) && faults_after < false_share_fault_threshold)
				{
					const u32 page_start = static_cast<u32>(index << table.page_shift);
					const address_range32 page_range = address_range32::start_length(page_start, page_size);

					if (!page_in_use || !page_in_use(page_range))
					{
						next &= ~page_policy_hash_on_use_bit;
						return_to_protection = true;
					}
				}

				if (next == value)
				{
					break;
				}

				if (entry.compare_exchange_weak(value, next, std::memory_order_acq_rel))
				{
					if (return_to_protection)
					{
						table.hash_on_use_pages.fetch_sub(1, std::memory_order_relaxed);
					}

					break;
				}
			}
		}
	}

	bool host_page_prefers_hash_on_use(u32 address)
	{
		return page_is_hash_on_use(host_page_policy(), address);
	}

	void note_false_share_fault(u32 address)
	{
		note_false_share_fault_impl(host_page_policy(), address);
	}

	address_range32 plan_section_mprotect_range(const address_range32& data, const address_range32& locked_range, bool page_aligned_trait, utils::protection prot, bool hash_all)
	{
		if (!data.valid() || !locked_range.valid())
		{
			return {};
		}

		if (prot == utils::protection::no)
		{
			return locked_range;
		}

		if (hash_all)
		{
			return {};
		}

		if (!page_aligned_trait || covers_host_pages(data))
		{
			return locked_range;
		}

		const u64 page = static_cast<u64>(utils::get_page_size());
		const u64 data_end = static_cast<u64>(data.end) + 1;
		const u32 first_page = static_cast<u32>(static_cast<u64>(data.start) & ~(page - 1));
		const u32 last_page = static_cast<u32>(static_cast<u64>(data.end) & ~(page - 1));
		const bool head_partial = (static_cast<u64>(data.start) % page) != 0;
		const bool tail_partial = (data_end % page) != 0;

		if (first_page == last_page)
		{
			// The whole section fits in one host page.  It is partial unless
			// the data happens to cover the page exactly (handled above).
			if (head_partial || tail_partial)
			{
				if (page_is_hash_on_use(host_page_policy(), first_page))
				{
					return {};
				}
			}

			return locked_range;
		}

		u64 lock_start = locked_range.start;
		u64 lock_end = locked_range.end;

		if (head_partial && page_is_hash_on_use(host_page_policy(), first_page))
		{
			lock_start = static_cast<u64>(first_page) + page;
		}

		if (tail_partial && page_is_hash_on_use(host_page_policy(), last_page))
		{
			lock_end = static_cast<u64>(last_page) - 1;
		}

		if (lock_start > lock_end)
		{
			return {};
		}

		return address_range32::start_end(static_cast<u32>(lock_start), static_cast<u32>(lock_end));
	}

	void buffered_section::init_lockable_range(const address_range32& range)
	{
		locked_range = range.to_page_range();
		AUDIT((locked_range.start == page_start(range.start)) || (locked_range.start == next_page(range.start)));
		AUDIT(locked_range.end <= page_end(range.end));
		ensure(locked_range.is_page_range());
	}

	buffered_section::buffered_section()
	{
		if (const auto* renderer = get_current_renderer())
		{
			multilane_hash = renderer->get_backend_config().supports_multilane_section_hash;
		}
	}

	void buffered_section::reset(const address_range32& memory_range, bool requires_page_aligned_protection)
	{
		ensure(memory_range.valid() && locked == false);

		cpu_range = address_range32(memory_range);
		confirmed_range.invalidate();
		locked_range.invalidate();
		mprotect_range.invalidate();

		protection = utils::protection::rw;
		protection_strat = section_protection_strategy::lock;
		page_aligned_trait = requires_page_aligned_protection;
		mem_hash = 0;
		locked = false;

		init_lockable_range(cpu_range);

		const bool partial_host_pages = requires_page_aligned_protection && !covers_host_pages(memory_range);

		if (memory_range.length() < min_lockable_data_size)
		{
			protection_strat = section_protection_strategy::hash;
		}
		else if (partial_host_pages)
		{
			protection_strat = section_protection_strategy::hybrid;
		}

		if (partial_host_pages)
		{
			register_partial_policy();
		}
	}

	void buffered_section::register_partial_policy()
	{
		auto& table = host_page_policy();
		table.partial_sections.fetch_add(1, std::memory_order_relaxed);

		const u64 page = static_cast<u64>(utils::get_page_size());
		const u64 start = cpu_range.start;
		const u64 end = static_cast<u64>(cpu_range.end) + 1;
		const u32 first_page = static_cast<u32>(start & ~(page - 1));
		const u32 last_page = static_cast<u32>(static_cast<u64>(cpu_range.end) & ~(page - 1));

		if ((start % page) != 0)
		{
			note_partial_page(table, first_page);
		}

		if ((end % page) != 0 && (last_page != first_page || (start % page) == 0))
		{
			note_partial_page(table, last_page);
		}
	}

	void buffered_section::invalidate_range()
	{
		ensure(!locked);

		cpu_range.invalidate();
		confirmed_range.invalidate();
		locked_range.invalidate();
		mprotect_range.invalidate();
		mem_hash = 0;
	}

	void buffered_section::compute_mprotect_range(utils::protection new_prot)
	{
		const address_range32 data = confirmed_range.valid() ? confirmed_range : cpu_range;
		const bool hash_all = (protection_strat == section_protection_strategy::hash);

		mprotect_range = plan_section_mprotect_range(data, locked_range, page_aligned_trait, new_prot, hash_all);
	}

	void buffered_section::protect(utils::protection new_prot, bool force)
	{
		if (new_prot == protection && !force) return;

		ensure(locked_range.is_page_range());
		AUDIT(!confirmed_range.valid() || confirmed_range.inside(cpu_range));

		const address_range32 old_mprotect = mprotect_range;
		const utils::protection old_prot = protection;
		const bool had_hold = locked && old_mprotect.valid() && old_prot != utils::protection::rw;

#ifdef TEXTURE_CACHE_DEBUG
		if (had_hold)
		{
			tex_cache_checker.remove(old_mprotect, old_prot);
		}
#endif // TEXTURE_CACHE_DEBUG

		page_protection_table& table = host_page_protection();

		if (new_prot == utils::protection::rw)
		{
			if (had_hold)
			{
				table.release(old_mprotect, old_prot);
#ifdef TEXTURE_CACHE_DEBUG
				sync_protection_checker(old_mprotect);
#endif
			}

			mprotect_range.invalidate();
			mem_hash = 0;
			protection = utils::protection::rw;
			locked = false;
			confirmed_range.invalidate();
			return;
		}

		compute_mprotect_range(new_prot);

		// A partial page may have retired to hash-on-use, or a confirmed range
		// may have grown.  Move the section's hold from the old protected set
		// to the new one, keeping each page's existing protection where the
		// two sets overlap with the same value.
		if (had_hold && mprotect_range.valid())
		{
			address_range32 overlap = old_mprotect;
			overlap.intersect(mprotect_range);

			if (overlap.valid() && old_prot != new_prot)
			{
				table.change(overlap, old_prot, new_prot);
			}

			for_each_range_difference(old_mprotect, mprotect_range, [&](const address_range32& r)
			{
				table.release(r, old_prot);
			});

			for_each_range_difference(mprotect_range, old_mprotect, [&](const address_range32& r)
			{
				table.acquire(r, new_prot);
			});
		}
		else if (had_hold)
		{
			table.release(old_mprotect, old_prot);
		}
		else if (mprotect_range.valid())
		{
			table.acquire(mprotect_range, new_prot);
		}

#ifdef TEXTURE_CACHE_DEBUG
		sync_protection_checker(old_mprotect);
		sync_protection_checker(mprotect_range);
#endif

		const address_range32 data = confirmed_range.valid() ? confirmed_range : cpu_range;

		if (has_hash_range(data))
		{
			mem_hash = fast_hash_internal();
		}
		else
		{
			mem_hash = 0;
		}

		protection = new_prot;
		locked = true;

#ifdef TEXTURE_CACHE_DEBUG
		if (locked && mprotect_range.valid())
		{
			tex_cache_checker.add(mprotect_range, protection);
		}
#endif // TEXTURE_CACHE_DEBUG
	}

	void buffered_section::protect(utils::protection prot, const std::pair<u32, u32>& new_confirm)
	{
		// new_confirm.first is an offset after cpu_range.start
		// new_confirm.second is the length (after cpu_range.start + new_confirm.first)

		// Save previous state to compare for changes
		const auto prev_confirmed_range = confirmed_range;

		if (prot != utils::protection::rw)
		{
			if (confirmed_range.valid())
			{
				confirmed_range.start = std::min(confirmed_range.start, cpu_range.start + new_confirm.first);
				confirmed_range.end = std::max(confirmed_range.end, cpu_range.start + new_confirm.first + new_confirm.second - 1);
			}
			else
			{
				confirmed_range = address_range32::start_length(cpu_range.start + new_confirm.first, new_confirm.second);
				ensure(!locked || locked_range.inside(confirmed_range.to_page_range()));
			}

			ensure(confirmed_range.inside(cpu_range));
			init_lockable_range(confirmed_range);
		}

		protect(prot, confirmed_range != prev_confirmed_range);
	}

	void buffered_section::unprotect()
	{
		AUDIT(protection != utils::protection::rw);
		protect(utils::protection::rw);
	}

	void buffered_section::discard(const address_range32& preserve)
	{
#ifdef TEXTURE_CACHE_DEBUG
		if (locked && mprotect_range.valid() && protection != utils::protection::rw)
		{
			tex_cache_checker.remove(mprotect_range, protection);
		}
#endif

		if (locked && mprotect_range.valid() && protection != utils::protection::rw)
		{
			if (preserve.valid())
			{
				host_page_protection().release_preserving(mprotect_range, protection, preserve);
			}
			else
			{
				host_page_protection().release(mprotect_range, protection);
			}
#ifdef TEXTURE_CACHE_DEBUG
			sync_protection_checker(mprotect_range);
#endif
		}

		protection = utils::protection::rw;
		confirmed_range.invalidate();
		mprotect_range.invalidate();
		mem_hash = 0;
		locked = false;
	}

	const address_range32& buffered_section::get_bounds(section_bounds bounds) const
	{
		switch (bounds)
		{
		case section_bounds::full_range:
			return cpu_range;
		case section_bounds::locked_range:
			return locked_range;
		case section_bounds::confirmed_range:
			return confirmed_range.valid() ? confirmed_range : cpu_range;
		default:
			fmt::throw_exception("Unreachable");
		}
	}

	bool buffered_section::has_hash_range(const address_range32& data) const
	{
		if (!data.valid())
		{
			return false;
		}

		if (!mprotect_range.valid())
		{
			return true;
		}

		return data.start < mprotect_range.start || data.end > mprotect_range.end;
	}

	bool buffered_section::has_hashed_range() const
	{
		if (!locked)
		{
			return false;
		}

		const address_range32 data = confirmed_range.valid() ? confirmed_range : cpu_range;
		return has_hash_range(data);
	}

	u64 buffered_section::fast_hash_range(const address_range32& hash_range, usz seed) const
	{
		const auto hash_length = hash_range.length();
		const auto cycles = hash_length / 8;
		auto rem = hash_length % 8;

		auto src = get_ptr<const char>(hash_range.start);
		auto data64 = reinterpret_cast<const u64*>(src);

		// The hash covers every byte: sampling would be faster and could
		// silently miss a write, which is not acceptable for a texture.  For a
		// hybrid section only the pages that are not write-protected are hashed,
		// so the loop covers the partial edges rather than the whole range.
		// A backend that advertises the multilane hash breaks the serial
		// multiply chain into four lanes so the loop is limited by the load,
		// not by dependency latency.  Other backends keep the
		// single-accumulator loop they shipped with until the lane version is
		// measured on them; the hash value never leaves the process, so the
		// two forms coexist safely.
		usz hash;

		if (multilane_hash)
		{
			usz h0 = seed;
			usz h1 = rpcs3::hash64(h0, 0x9e3779b97f4a7c15ull);
			usz h2 = rpcs3::hash64(h0, 0xc2b2ae3d27d4eb4full);
			usz h3 = rpcs3::hash64(h0, 0x165667b19e3779f9ull);

			unsigned i = 0;
			for (; i + 4 <= cycles; i += 4)
			{
				h0 = rpcs3::hash64(h0, data64[i + 0]);
				h1 = rpcs3::hash64(h1, data64[i + 1]);
				h2 = rpcs3::hash64(h2, data64[i + 2]);
				h3 = rpcs3::hash64(h3, data64[i + 3]);
			}

			for (; i < cycles; ++i)
			{
				h0 = rpcs3::hash64(h0, data64[i]);
			}

			hash = h0 ^ std::rotl(h1, 17) ^ std::rotl(h2, 31) ^ std::rotl(h3, 47);
		}
		else
		{
			hash = seed;

			for (unsigned i = 0; i < cycles; ++i)
			{
				hash = rpcs3::hash64(hash, data64[i]);
			}
		}

		if (rem) [[unlikely]] // Data often aligned to some power of 2
		{
			src += hash_length - rem;

			if (rem > 4)
			{
				hash = rpcs3::hash64(hash, *reinterpret_cast<const u32*>(src));
				src += 4;
				rem -= 4;
			}

			if (rem > 2)
			{
				hash = rpcs3::hash64(hash, *reinterpret_cast<const u16*>(src));
				src += 2;
				rem -= 2;
			}

			while (rem--)
			{
				hash = rpcs3::hash64(hash, *reinterpret_cast<const u8*>(src));
				src++;
			}
		}

		return hash;
	}

	u64 buffered_section::fast_hash_internal() const
	{
		const address_range32 data = confirmed_range.valid() ? confirmed_range : cpu_range;
		usz hash = rpcs3::fnv_seed;

		if (!mprotect_range.valid())
		{
			return fast_hash_range(data, hash);
		}

		bool hashed = false;

		if (data.start < mprotect_range.start)
		{
			const u32 end = std::min(data.end, mprotect_range.start - 1);

			if (data.start <= end)
			{
				hash = fast_hash_range(address_range32::start_end(data.start, end), hash);
				hashed = true;
			}
		}

		if (data.end > mprotect_range.end)
		{
			const u32 start = std::max(data.start, mprotect_range.end + 1);

			if (start <= data.end)
			{
				hash = fast_hash_range(address_range32::start_end(start, data.end), hash);
				hashed = true;
			}
		}

		return hashed ? hash : 0;
	}

	bool buffered_section::is_locked(bool actual_page_flags) const
	{
		if (!actual_page_flags || !locked)
		{
			return locked;
		}

		return mprotect_range.valid();
	}

	bool buffered_section::sync() const
	{
		if (!locked)
		{
			return true;
		}

		const address_range32 data = confirmed_range.valid() ? confirmed_range : cpu_range;

		if (!has_hash_range(data))
		{
			return true;
		}

		return (fast_hash_internal() == mem_hash);
	}

	namespace blit_engine_helpers
	{
		// Applies reverse-scan subpixel correction and computes the mirror/flip adjustments for the source.
		void apply_pixel_transforms(
			rsx::blit_src_info& src,
			const rsx::blit_dst_info& dst,
			typeless_xfer& typeless_info,
			u32& src_address,
			u16& src_w,
			u16& src_h,
			u8 src_bpp)
		{
			if (true) // This block is a debug/sanity check and should be optionally disabled with a config option
			{
				// Do subpixel correction in the special case of reverse scanning
				// When reverse scanning, pixel0 is at offset = (dimension - 1)
				if (dst.scale_y < 0.f && src.offset_y)
				{
					if (src.offset_y = (src.height - src.offset_y);
						src.offset_y == 1)
					{
						src.offset_y = 0;
					}
				}

				if (dst.scale_x < 0.f && src.offset_x)
				{
					if (src.offset_x = (src.width - src.offset_x);
						src.offset_x == 1)
					{
						src.offset_x = 0;
					}
				}

				if ((src_h + src.offset_y) > src.height) [[unlikely]]
				{
					// TODO: Special case that needs wrapping around (custom blit)
					rsx_log.error("Transfer cropped in Y, src_h=%d, offset_y=%d, block_h=%d", src_h, src.offset_y, src.height);
					src_h = src.height - src.offset_y;
				}

				if ((src_w + src.offset_x) > src.width) [[unlikely]]
				{
					// TODO: Special case that needs wrapping around (custom blit)
					rsx_log.error("Transfer cropped in X, src_w=%d, offset_x=%d, block_w=%d", src_w, src.offset_x, src.width);
					src_w = src.width - src.offset_x;
				}
			}

			if (dst.scale_y < 0.f)
			{
				typeless_info.flip_vertical = true;
				src_address -= (src.pitch * (src_h - 1));
			}

			if (dst.scale_x < 0.f)
			{
				typeless_info.flip_horizontal = true;
				src_address += (src.width - src_w) * src_bpp;
			}
		}

		// Given a surface's actual bpp, decide whether the blit side must be typeless and pick its format.
		void configure_typeless_format(
			/*out*/ bool& is_typeless,
			/*out*/ f32& scaling_hint,
			/*out*/ u32& gcm_format,
			u8 surface_bpp,
			u8 blit_bpp,
			bool is_argb8,
			bool surface_is_depth,
			bool is_format_convert)
		{
			const bool typeless = (surface_bpp != blit_bpp || is_format_convert);

			if (!typeless) [[likely]]
			{
				// Use format as-is
				gcm_format = helpers::get_sized_blit_format(is_argb8, surface_is_depth, false);
			}
			else
			{
				// Enable type scaling
				is_typeless = true;
				scaling_hint = static_cast<f32>(surface_bpp) / blit_bpp;
				gcm_format = helpers::get_sized_blit_format(is_argb8, false, is_format_convert);
			}
		}

		// Whether a cached surface's format is an acceptable source for a blit.
		// Only accept 16-bit data for 16-bit transfers and 32-bit for 32-bit transfers.
		// NOTE: some formats are copy-compatible but not scaling-compatible (hence the is_copy_op / dst_is_render_target checks).
		bool is_blit_source_format_compatible(u32 gcm_format, bool src_is_argb8, bool is_copy_op, bool dst_is_render_target)
		{
			switch (gcm_format)
			{
			case CELL_GCM_TEXTURE_X32_FLOAT:
			case CELL_GCM_TEXTURE_Y16_X16:
			case CELL_GCM_TEXTURE_Y16_X16_FLOAT:
				// Should be copy compatible but not scaling compatible
				return src_is_argb8 && (is_copy_op || dst_is_render_target);
			case CELL_GCM_TEXTURE_DEPTH24_D8:
			case CELL_GCM_TEXTURE_DEPTH24_D8_FLOAT:
				// Should be copy compatible but not scaling compatible
				return src_is_argb8 && (is_copy_op || !dst_is_render_target);
			case CELL_GCM_TEXTURE_A8R8G8B8:
			case CELL_GCM_TEXTURE_D8R8G8B8:
				// Perfect match
				return src_is_argb8;
			case CELL_GCM_TEXTURE_X16:
			case CELL_GCM_TEXTURE_G8B8:
			case CELL_GCM_TEXTURE_A1R5G5B5:
			case CELL_GCM_TEXTURE_A4R4G4B4:
			case CELL_GCM_TEXTURE_D1R5G5B5:
			case CELL_GCM_TEXTURE_R5G5B5A1:
				// Copy compatible
				return !src_is_argb8 && (is_copy_op || dst_is_render_target);
			case CELL_GCM_TEXTURE_DEPTH16:
			case CELL_GCM_TEXTURE_DEPTH16_FLOAT:
				// Copy compatible
				return !src_is_argb8 && (is_copy_op || !dst_is_render_target);
			case CELL_GCM_TEXTURE_R5G6B5:
				// Perfect match
				return !src_is_argb8;
			default:
				return false;
			}
		}

		// Decides whether a transfer into main memory should run on the GPU or fall back to a CPU memcpy.
		// Pure heuristic: the caller applies the returned effects (early-out, rtt discard, collision handling).
		transfer_configuration configure_transfer_mode(
			const rsx::blit_src_info& src,
			const rsx::blit_dst_info& dst,
			bool dst_is_render_target,
			bool is_copy_op,
			bool is_format_convert,
			bool dst_is_tiled,
			bool src_is_tiled,
			u16 src_w,
			u16 src_h,
			u16 dst_w,
			u16 dst_h,
			u32 dst_address)
		{
			transfer_configuration config{};

			// Determine whether to perform this transfer on CPU or GPU (src data may not be graphical)
			const bool is_trivial_copy = is_copy_op && !is_format_convert && !dst.swizzled && !dst_is_tiled && !src_is_tiled;
			const bool is_block_transfer = (dst_w == src_w && dst_h == src_h && (src.pitch == dst.pitch || src_h == 1));
			const bool is_mirror_op = (dst.scale_x < 0.f || dst.scale_y < 0.f);

			// Always use GPU blit if src or dst is in the surface store
			if (dst_is_render_target)
			{
				if (is_trivial_copy && src_h == 1)
				{
					dst_is_render_target = false;
					config.discard_dst_render_target = true;
				}
				else
				{
					return config;
				}
			}

			if (is_trivial_copy)
			{
				// Check if trivial memcpy can perform the same task
				// Used to copy programs and arbitrary data to the GPU in some cases
				// NOTE: This case overrides the GPU texture scaling option
				if (is_block_transfer && !is_mirror_op)
				{
					config.fall_back_to_cpu = true;
					return config;
				}
			}

			if (!g_cfg.video.use_gpu_texture_scaling && !dst_is_tiled && !src_is_tiled)
			{
				if (dst.swizzled)
				{
					// Swizzle operation requested. Use fallback
					config.fall_back_to_cpu = true;
					return config;
				}

				if (is_trivial_copy && get_location(dst_address) != CELL_GCM_LOCATION_LOCAL)
				{
					// Trivial copy and the destination is in XDR memory
					config.fall_back_to_cpu = true;
					return config;
				}
			}

			return config;
		}

		// Verifies that the memory range defined by [base_address, write_end] actually exists in VM
		// The heurestic-defined block_end input is speculative. e.g We may be rendering to one corner of a larger image.
		// Returns true if we can use the entire range, false if we can only use the [base_address, write_end] area
		bool validate_memory_range(u32 base_address, u32 write_end, u32 block_end)
		{
			if (block_end <= write_end)
			{
				return true;
			}

			// Confirm if the pages actually exist in vm
			if (get_location(base_address) == CELL_GCM_LOCATION_LOCAL)
			{
				const auto vram_end = rsx::get_current_renderer()->local_mem_size + rsx::constants::local_mem_base;
				return block_end <= vram_end;
			}

			// Main memory block validation
			return vm::check_addr(write_end, vm::page_readable, (block_end - write_end));
		}

		// Reverse projects output clip rect back onto the source input.
		// This cuts out a post-transfer clip operation at the cost of possible edge bleed.
		void reproject_clip_offsets(
			rsx::blit_dst_info& dst_info,
			areai& src_area,
			u16 max_dst_width,
			u16 max_dst_height,
			f32 scale_x,
			f32 scale_y,
			const typeless_xfer& typeless_info)
		{
			// Validate clipping region
			if ((dst_info.offset_x + dst_info.clip_x + dst_info.clip_width) > max_dst_width) dst_info.clip_x = 0;
			if ((dst_info.offset_y + dst_info.clip_y + dst_info.clip_height) > max_dst_height) dst_info.clip_y = 0;

			// Reproject clip offsets onto source to simplify blit
			if (dst_info.clip_x || dst_info.clip_y)
			{
				const u16 scaled_clip_offset_x = static_cast<u16>(dst_info.clip_x / (scale_x * typeless_info.src_scaling_hint));
				const u16 scaled_clip_offset_y = static_cast<u16>(dst_info.clip_y / scale_y);

				src_area.x1 += scaled_clip_offset_x;
				src_area.x2 += scaled_clip_offset_x;
				src_area.y1 += scaled_clip_offset_y;
				src_area.y2 += scaled_clip_offset_y;
			}
		}

		// Reconcile cross-aspect transfers. Transfers cannot go across aspects due to API limitations.
		void reconcile_depth_color_typeless(
			typeless_xfer& typeless_info,
			bool src_is_argb8,
			bool dst_is_argb8)
		{
			if (typeless_info.src_gcm_format == typeless_info.dst_gcm_format) [[ likely ]]
			{
				return;
			}

			const auto src_is_depth = texture_cache_helpers::is_gcm_depth_format(typeless_info.src_gcm_format);
			const auto dst_is_depth = helpers::is_gcm_depth_format(typeless_info.dst_gcm_format);

			if (src_is_depth == dst_is_depth)
			{
				return;
			}

			// Make the depth side typeless because the other side is guaranteed to be color
			if (src_is_depth)
			{
				// SRC is depth, transfer must be done typelessly
				if (!typeless_info.src_is_typeless)
				{
					typeless_info.src_is_typeless = true;
					typeless_info.src_gcm_format = helpers::get_sized_blit_format(src_is_argb8, false, false);
				}

				return;
			}

			// DST is depth, transfer must be done typelessly
			if (!typeless_info.dst_is_typeless)
			{
				typeless_info.dst_is_typeless = true;
				typeless_info.dst_gcm_format = helpers::get_sized_blit_format(dst_is_argb8, false, false);
			}
		}
	}
}
