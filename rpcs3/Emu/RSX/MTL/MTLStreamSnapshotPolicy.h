#pragma once

#include "Utilities/address_range.h"
#include "util/types.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

// The rules and bookkeeping for promoted stream snapshots.  Nothing here names
// Metal: the cache drives a small backend interface, so promotion, shared-page
// invalidation, demotion and the memory cap are exercised without a device.

namespace mtl
{
	constexpr u32 stream_snapshot_min_bytes = 16u * 1024u;
	constexpr u32 stream_snapshot_promotion_frames = 3;
	constexpr u32 stream_snapshot_demotion_invalidations = 3;
	constexpr u32 stream_snapshot_demotion_window = 60;

	// The cap is a working-set band, not a fixed tuning constant: small devices
	// get a quarter of the room a larger device gets.
	inline constexpr u64 stream_snapshot_cap_for(u64 recommended_working_set)
	{
		if (recommended_working_set && recommended_working_set <= (8ull << 30))
		{
			return 64ull << 20;
		}

		return 256ull << 20;
	}

	struct stream_snapshot_key
	{
		u32 address = 0;
		u32 length = 0;
		u64 contract = 0;

		bool operator==(const stream_snapshot_key& other) const = default;
	};

	struct stream_snapshot_key_hash
	{
		usz operator()(const stream_snapshot_key& key) const noexcept
		{
			u64 h = key.address;
			h = (h * 0x9e3779b97f4a7c15ull) ^ key.length;
			h = (h * 0x9e3779b97f4a7c15ull) ^ key.contract;
			h ^= h >> 29;
			return static_cast<usz>(h);
		}
	};

	struct stream_snapshot_lookup
	{
		bool hit = false;
		void* storage = nullptr;
		u64 resource_id = 0;
		u32 offset = 0;
	};

	enum class stream_snapshot_observation : u8
	{
		none,
		probation,
		promote,
		already_valid,
		demoted
	};

	struct stream_snapshot_counters
	{
		u64 hits = 0;
		u64 misses = 0;
		u64 promotions = 0;
		u64 copies = 0;
		u64 invalidations = 0;
		u64 evictions = 0;
		u64 demotions = 0;
		u64 protection_failures = 0;
		u64 copy_failures = 0;
	};

	// The cache owns one storage object per promoted key.  The backend makes
	// and retires it; the page and state operations go through the shared
	// protection table in the real backend.
	struct stream_snapshot_backend
	{
		virtual ~stream_snapshot_backend() = default;

		virtual void* allocate(u32 length) = 0;
		virtual void release(void* storage) = 0;
		virtual u64 resource_id(const void* storage) const = 0;
		virtual bool copy_guest(u32 address, u32 length, void* storage) = 0;
		virtual u64 fingerprint(u32 address, u32 length) = 0;
		virtual bool committed(u32 address, u32 length) = 0;

		virtual bool protect_ro(const utils::address_range32& pages) = 0;
		virtual void unprotect_ro(const utils::address_range32& pages, const utils::address_range32* preserve) = 0;
		virtual void flush_pages(u32 address) = 0;
		virtual utils::protection effective_protection(u32 page) = 0;
	};

	struct stream_snapshot_record
	{
		stream_snapshot_key key{};
		std::atomic<bool> valid{false};
		void* storage = nullptr;
		u64 resource_id = 0;
		u32 allocated_bytes = 0;

		u32 stable_frames = 0;
		u64 probation_fingerprint = 0;
		u64 last_seen_frame = 0;
		u64 last_used_frame = 0;
		u64 generation = 0;

		std::array<u64, stream_snapshot_demotion_invalidations> invalidation_frames{};
		u32 invalidation_count = 0;

		bool holding = false;
		bool promoted = false;
		bool permanently_demoted = false;
		utils::address_range32 pages{};
	};

	class stream_snapshot_core
	{
	public:
		explicit stream_snapshot_core(stream_snapshot_backend* backend = nullptr, u64 recommended_working_set = 0)
			: m_backend(backend)
			, m_cap(stream_snapshot_cap_for(recommended_working_set))
		{
		}

		void set_backend(stream_snapshot_backend* backend, u64 recommended_working_set)
		{
			std::lock_guard lock(m_mutex);
			m_backend = backend;
			m_cap = stream_snapshot_cap_for(recommended_working_set);
		}

		void set_enabled(bool enabled)
		{
			std::lock_guard lock(m_mutex);
			m_enabled = enabled;
		}

		bool enabled() const
		{
			std::lock_guard lock(m_mutex);
			return m_enabled;
		}

		u64 cap() const
		{
			std::lock_guard lock(m_mutex);
			return m_cap;
		}

		u64 charged_bytes() const
		{
			std::lock_guard lock(m_mutex);
			return charged_bytes_locked();
		}

		u64 current_frame() const
		{
			std::lock_guard lock(m_mutex);
			return m_current_frame;
		}

		stream_snapshot_counters counters() const
		{
			std::lock_guard lock(m_mutex);
			return m_counters;
		}

		static utils::address_range32 page_range_of(const stream_snapshot_key& key)
		{
			if (!key.length || static_cast<u64>(key.address) + key.length > 0x1'0000'0000ull)
			{
				return {};
			}

			return utils::address_range32::start_length(key.address, key.length).to_page_range();
		}

		stream_snapshot_lookup lookup(const stream_snapshot_key& key, u64 frame)
		{
			stream_snapshot_lookup out;
			std::lock_guard lock(m_mutex);

			if (!m_enabled || !m_backend || !page_range_of(key).valid())
			{
				++m_counters.misses;
				return out;
			}

			const auto it = m_entries.find(key);

			if (it == m_entries.end())
			{
				++m_counters.misses;
				return out;
			}

			stream_snapshot_record& entry = *it->second;

			if (entry.permanently_demoted || !entry.valid.load(std::memory_order_acquire) || !entry.storage)
			{
				++m_counters.misses;
				return out;
			}

			entry.last_used_frame = frame;
			++m_counters.hits;
			out.hit = true;
			out.storage = entry.storage;
			out.resource_id = entry.resource_id;
			out.offset = 0;
			return out;
		}

		stream_snapshot_observation observe(const stream_snapshot_key& key, u64 frame)
		{
			stream_snapshot_observation state = stream_snapshot_observation::none;
			u64 generation = 0;

			{
				std::lock_guard lock(m_mutex);

				if (!m_enabled || !m_backend || !page_range_of(key).valid() || key.length < stream_snapshot_min_bytes)
				{
					return state;
				}

				if (!m_backend->committed(key.address, key.length))
				{
					return state;
				}

				if (auto found = m_entries.find(key); found != m_entries.end())
				{
					stream_snapshot_record& existing = *found->second;

					if (existing.permanently_demoted)
					{
						return stream_snapshot_observation::demoted;
					}

					if (existing.valid.load(std::memory_order_acquire))
					{
						existing.last_used_frame = frame;
						return stream_snapshot_observation::already_valid;
					}

					if (existing.last_seen_frame == frame)
					{
						// A second draw in the same frame does not advance the
						// consecutive-frame count.
						return stream_snapshot_observation::probation;
					}
				}
			}

			// The content read runs outside the lock: a fault into a render-target
			// hold re-enters the cache on this thread and must be able to invalidate.
			const u64 fingerprint = m_backend->fingerprint(key.address, key.length);

			{
				std::lock_guard lock(m_mutex);

				if (!m_enabled || !m_backend)
				{
					return stream_snapshot_observation::none;
				}

				auto& slot = m_entries[key];

				if (!slot)
				{
					slot = std::make_unique<stream_snapshot_record>();
					slot->key = key;
					slot->pages = page_range_of(key);
				}

				stream_snapshot_record& entry = *slot;

				if (entry.permanently_demoted)
				{
					return stream_snapshot_observation::demoted;
				}

				if (entry.valid.load(std::memory_order_acquire))
				{
					entry.last_used_frame = frame;
					return stream_snapshot_observation::already_valid;
				}

				if (entry.last_seen_frame == frame)
				{
					return stream_snapshot_observation::probation;
				}

				if (entry.last_seen_frame && frame == entry.last_seen_frame + 1 &&
					entry.stable_frames && entry.probation_fingerprint == fingerprint)
				{
					++entry.stable_frames;
				}
				else
				{
					entry.stable_frames = 1;
					entry.probation_fingerprint = fingerprint;
				}

				entry.last_seen_frame = frame;

				if (entry.stable_frames < stream_snapshot_promotion_frames)
				{
					return stream_snapshot_observation::probation;
				}

				state = stream_snapshot_observation::probation;
				generation = entry.generation;
			}

			// Promotion: the storage is kept across a failed copy only long enough
			// to have a stable owner; every failure rolls the holds back and uses
			// the ring for this draw.
			void* storage = nullptr;
			bool allocated_now = false;

			{
				std::lock_guard lock(m_mutex);

				if (!m_enabled || !m_backend)
				{
					return stream_snapshot_observation::none;
				}

				auto found = m_entries.find(key);

				if (found == m_entries.end())
				{
					return stream_snapshot_observation::none;
				}

				stream_snapshot_record& entry = *found->second;

				if (entry.permanently_demoted || entry.valid.load(std::memory_order_acquire))
				{
					return stream_snapshot_observation::none;
				}

				if (entry.storage)
				{
					storage = entry.storage;
				}
				else
				{
					if (!ensure_capacity_locked(key, key.length))
					{
						return stream_snapshot_observation::none;
					}

					storage = m_backend->allocate(key.length);

					if (!storage)
					{
						return stream_snapshot_observation::none;
					}

					allocated_now = true;
					entry.storage = storage;
					entry.resource_id = m_backend->resource_id(storage);
					entry.allocated_bytes = key.length;
				}

				if (!acquire_holds_locked(entry))
				{
					++m_counters.protection_failures;

					if (allocated_now)
					{
						entry.storage = nullptr;
						entry.resource_id = 0;
						entry.allocated_bytes = 0;
						m_backend->release(storage);
					}

					return stream_snapshot_observation::none;
				}

				generation = entry.generation;
			}

			m_backend->flush_pages(key.address);
			const bool copied = m_backend->copy_guest(key.address, key.length, storage);

			{
				std::lock_guard lock(m_mutex);

				if (copied)
				{
					++m_counters.copies;
				}
				else
				{
					++m_counters.copy_failures;
				}

				auto found = m_entries.find(key);

				if (found == m_entries.end())
				{
					if (allocated_now)
					{
						m_backend->release(storage);
					}
					state = stream_snapshot_observation::none;
				}
				else
				{
					stream_snapshot_record& entry = *found->second;

					if (copied && !entry.permanently_demoted && entry.generation == generation &&
						entry.storage == storage && !entry.valid.load(std::memory_order_acquire))
					{
						entry.promoted = true;
						entry.stable_frames = 0;
						entry.probation_fingerprint = 0;
						entry.last_used_frame = frame;
						entry.valid.store(true, std::memory_order_release);
						++m_counters.promotions;
						state = stream_snapshot_observation::promote;
					}
					else
					{
						if (entry.holding)
						{
							release_holds_locked(entry, nullptr);
						}

						if (entry.generation == generation && entry.storage == storage)
						{
							entry.storage = nullptr;
							entry.resource_id = 0;
							entry.allocated_bytes = 0;
							entry.promoted = false;
							m_backend->release(storage);
						}

						state = stream_snapshot_observation::none;
					}
				}
			}

			return state;
		}

		bool invalidate_write_address(u32 address, u64 frame)
		{
			bool touched = false;
			std::lock_guard lock(m_mutex);

			if (!m_enabled || !m_backend)
			{
				return false;
			}

			const u32 page_size = static_cast<u32>(utils::get_page_size());
			const u32 page = utils::page_start(address);
			const auto page_range = utils::address_range32::start_length(page, page_size);

			for (auto& [key, slot] : m_entries)
			{
				stream_snapshot_record& entry = *slot;

				if (!entry.pages.valid() || !entry.pages.overlaps(page_range))
				{
					continue;
				}

				if (invalidate_entry_locked(entry, frame, nullptr))
				{
					touched = true;
				}
			}

			if (!touched)
			{
				return false;
			}

			// Report handled only when this cache's release left nothing else
			// blocking the page; another owner answers its own fault.
			return m_backend->effective_protection(page) == utils::protection::rw;
		}

		bool invalidate_range(const utils::address_range32& range, u64 frame, bool preserve_fault_range)
		{
			std::lock_guard lock(m_mutex);

			if (!m_enabled || !m_backend || !range.valid())
			{
				return false;
			}

			bool touched = false;
			const utils::address_range32 preserve = preserve_fault_range ? range.to_page_range() : utils::address_range32{};

			for (auto& [key, slot] : m_entries)
			{
				stream_snapshot_record& entry = *slot;

				if (!entry.pages.valid() || !entry.pages.overlaps(range))
				{
					continue;
				}

				if (invalidate_entry_locked(entry, frame, preserve.valid() ? &preserve : nullptr))
				{
					touched = true;
				}
			}

			return touched;
		}

		void begin_frame(u64 frame)
		{
			std::vector<void*> retired;

			{
				std::lock_guard lock(m_mutex);
				m_current_frame = frame;
				drain_pending_locked(retired);
			}

			release_list(retired);
		}

		void shutdown()
		{
			std::vector<void*> retired;
			std::vector<void*> storages;

			{
				std::lock_guard lock(m_mutex);

				if (m_backend)
				{
					for (auto& [key, slot] : m_entries)
					{
						stream_snapshot_record& entry = *slot;

						entry.valid.store(false, std::memory_order_release);

						if (entry.holding)
						{
							release_holds_locked(entry, nullptr);
						}

						if (entry.storage)
						{
							storages.push_back(entry.storage);
							entry.storage = nullptr;
						}
					}
				}

				drain_pending_locked(retired);
				m_entries.clear();
				m_page_refs.clear();
			}

			if (m_backend)
			{
				for (void* storage : retired)
				{
					m_backend->release(storage);
				}

				for (void* storage : storages)
				{
					m_backend->release(storage);
				}
			}
		}

		std::vector<stream_snapshot_key> promoted_keys() const
		{
			std::vector<stream_snapshot_key> keys;
			std::lock_guard lock(m_mutex);

			for (const auto& [key, slot] : m_entries)
			{
				if (slot->valid.load(std::memory_order_relaxed))
				{
					keys.push_back(key);
				}
			}

			return keys;
		}

	private:
		template <typename Fn>
		static void for_each_page_run(std::vector<u32> pages, Fn&& fn)
		{
			if (pages.empty())
			{
				return;
			}

			std::sort(pages.begin(), pages.end());
			pages.erase(std::unique(pages.begin(), pages.end()), pages.end());

			const u32 page_size = static_cast<u32>(utils::get_page_size());
			u32 run_start = pages.front();
			u32 run_end = run_start;

			for (usz index = 1; index < pages.size(); ++index)
			{
				const u32 page = pages[index];

				if (page == run_end + page_size)
				{
					run_end = page;
					continue;
				}

				fn(utils::address_range32::start_length(run_start, run_end - run_start + page_size));
				run_start = run_end = page;
			}

			fn(utils::address_range32::start_length(run_start, run_end - run_start + page_size));
		}

		u64 charged_bytes_locked() const
		{
			u64 total = 0;

			for (const auto& [key, slot] : m_entries)
			{
				if (slot->storage)
				{
					total += slot->allocated_bytes;
				}
			}

			return total;
		}

		void release_list(const std::vector<void*>& retired)
		{
			if (retired.empty() || !m_backend)
			{
				return;
			}

			for (void* storage : retired)
			{
				m_backend->release(storage);
			}
		}

		void drain_pending_locked(std::vector<void*>& retired)
		{
			if (m_pending_release.empty())
			{
				return;
			}

			retired.insert(retired.end(), m_pending_release.begin(), m_pending_release.end());
			m_pending_release.clear();
		}

		bool ensure_capacity_locked(const stream_snapshot_key& incoming, u32 needed)
		{
			if (needed > m_cap)
			{
				return false;
			}

			while (charged_bytes_locked() + needed > m_cap)
			{
				stream_snapshot_record* victim = nullptr;

				for (auto& [key, slot] : m_entries)
				{
					if (key == incoming || !slot->storage)
					{
						continue;
					}

					if (!victim || slot->last_used_frame < victim->last_used_frame ||
						(slot->last_used_frame == victim->last_used_frame && slot->allocated_bytes < victim->allocated_bytes))
					{
						victim = slot.get();
					}
				}

				if (!victim)
				{
					return false;
				}

				void* storage = victim->storage;
				victim->valid.store(false, std::memory_order_release);

				if (victim->holding)
				{
					release_holds_locked(*victim, nullptr);
				}

				victim->storage = nullptr;
				victim->resource_id = 0;
				victim->allocated_bytes = 0;
				victim->promoted = false;
				victim->stable_frames = 0;
				victim->probation_fingerprint = 0;
				victim->last_seen_frame = 0;
				++m_counters.evictions;

				if (m_backend)
				{
					m_backend->release(storage);
				}
			}

			return true;
		}

		bool acquire_holds_locked(stream_snapshot_record& entry)
		{
			if (!m_backend || !entry.pages.valid())
			{
				return false;
			}

			if (entry.holding)
			{
				return true;
			}

			const u32 page_size = static_cast<u32>(utils::get_page_size());
			std::vector<u32> fresh;

			for (u64 p = entry.pages.start; p <= entry.pages.end; p += page_size)
			{
				const u32 page = static_cast<u32>(p);
				u32& refs = m_page_refs[page];

				if (refs == 0)
				{
					fresh.push_back(page);
				}

				++refs;
			}

			bool ok = true;
			std::vector<utils::address_range32> acquired;

			for_each_page_run(fresh,
				[&](utils::address_range32 run)
				{
					if (ok && !m_backend->protect_ro(run))
					{
						ok = false;
						return;
					}

					if (ok)
					{
						acquired.push_back(run);
					}
				});

			if (!ok)
			{
				for (auto it = acquired.rbegin(); it != acquired.rend(); ++it)
				{
					m_backend->unprotect_ro(*it, nullptr);
				}

				for (u64 p = entry.pages.start; p <= entry.pages.end; p += page_size)
				{
					const u32 page = static_cast<u32>(p);

					if (auto found = m_page_refs.find(page); found != m_page_refs.end())
					{
						if (--found->second == 0)
						{
							m_page_refs.erase(found);
						}
					}
				}

				return false;
			}

			entry.holding = true;
			return true;
		}

		void release_holds_locked(stream_snapshot_record& entry, const utils::address_range32* preserve)
		{
			if (!entry.holding)
			{
				return;
			}

			entry.holding = false;

			if (!entry.pages.valid())
			{
				return;
			}

			const u32 page_size = static_cast<u32>(utils::get_page_size());
			std::vector<u32> freed;

			for (u64 p = entry.pages.start; p <= entry.pages.end; p += page_size)
			{
				const u32 page = static_cast<u32>(p);
				const auto found = m_page_refs.find(page);

				if (found == m_page_refs.end())
				{
					continue;
				}

				if (--found->second == 0)
				{
					m_page_refs.erase(found);
					freed.push_back(page);
				}
			}

			if (!m_backend)
			{
				return;
			}

			for_each_page_run(freed,
				[&](utils::address_range32 run)
				{
					m_backend->unprotect_ro(run, preserve && preserve->valid() && preserve->overlaps(run) ? preserve : nullptr);
				});
		}

		void record_invalidation_locked(stream_snapshot_record& entry, u64 frame)
		{
			++m_counters.invalidations;

			std::array<u64, stream_snapshot_demotion_invalidations> kept{};
			u32 kept_count = 0;

			for (u32 index = 0; index < entry.invalidation_count; ++index)
			{
				const u64 recorded = entry.invalidation_frames[index];

				if (frame >= recorded && frame - recorded <= stream_snapshot_demotion_window)
				{
					kept[kept_count++] = recorded;
				}
			}

			if (kept_count < stream_snapshot_demotion_invalidations)
			{
				kept[kept_count++] = frame;
			}
			else
			{
				kept[0] = kept[1];
				kept[1] = kept[2];
				kept[2] = frame;
			}

			entry.invalidation_frames = kept;
			entry.invalidation_count = kept_count;

			if (entry.invalidation_count >= stream_snapshot_demotion_invalidations)
			{
				entry.permanently_demoted = true;
				entry.promoted = false;
				entry.valid.store(false, std::memory_order_release);
				++m_counters.demotions;

				if (entry.storage)
				{
					m_pending_release.push_back(entry.storage);
					entry.storage = nullptr;
					entry.resource_id = 0;
					entry.allocated_bytes = 0;
				}
			}
		}

		bool invalidate_entry_locked(stream_snapshot_record& entry, u64 frame, const utils::address_range32* preserve)
		{
			const bool was_valid = entry.valid.exchange(false, std::memory_order_acq_rel);
			const bool was_promoted = entry.promoted;
			const bool was_holding = entry.holding;

			if (was_valid || was_promoted || was_holding)
			{
				++entry.generation;
			}

			if (was_holding)
			{
				release_holds_locked(entry, preserve);
			}

			entry.stable_frames = 0;
			entry.probation_fingerprint = 0;
			entry.promoted = false;

			if (was_valid || was_promoted)
			{
				record_invalidation_locked(entry, frame);
				return true;
			}

			// A held range that had not finished promotion still needs the
			// fault answered, but it was never a valid snapshot to count.
			return was_holding;
		}

		std::unordered_map<stream_snapshot_key, std::unique_ptr<stream_snapshot_record>, stream_snapshot_key_hash> m_entries;
		std::unordered_map<u32, u32> m_page_refs;
		std::vector<void*> m_pending_release;
		mutable std::mutex m_mutex;
		stream_snapshot_backend* m_backend = nullptr;
		u64 m_cap = stream_snapshot_cap_for(0);
		u64 m_current_frame = 0;
		bool m_enabled = true;
		stream_snapshot_counters m_counters{};
	};
}
