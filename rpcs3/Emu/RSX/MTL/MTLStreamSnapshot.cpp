#include "MTLDevice.h"

#include "MTLStreamSnapshot.h"

#ifdef RSX_ENABLE_METAL4

#include "MTLInstrumentation.h"
#include "MTLMemoryLedger.h"
#include "MTLResourceManager.h"
#include "MTLStats.h"

#include "Emu/Memory/vm.h"
#include "Emu/RSX/Host/MM.h"
#include "util/fnv_hash.hpp"
#include "util/logs.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace mtl
{
	namespace
	{
		// One promoted snapshot: a shared buffer plus the byte-addressed view the
		// vertex stage binds.  Both are retired together.
		struct snapshot_storage
		{
			MTL::Buffer* buffer = nullptr;
			MTL::Texture* view = nullptr;
		};

		MTL::Texture* make_snapshot_view(MTL::Buffer* buffer, u64 length)
		{
			MTL::TextureDescriptor* descriptor = MTL::TextureDescriptor::textureBufferDescriptor(
				MTL::PixelFormatR8Uint, length, MTL::ResourceStorageModeShared, MTL::TextureUsageShaderRead);

			// A class-method descriptor is autoreleased; hold it for the call only.
			descriptor->retain();
			MTL::Texture* view = buffer->newTexture(descriptor, 0, std::max<u64>(length, 4));
			descriptor->release();
			return view;
		}
	} // namespace

	class stream_snapshot_metal_backend final : public stream_snapshot_backend
	{
	public:
		void set_resources(resource_manager* resources)
		{
			m_resources = resources;
		}

		void* allocate(u32 length) override
		{
			if (!m_resources || !length)
			{
				return nullptr;
			}

			MTL::Buffer* buffer = m_resources->new_buffer(length, MTL::StorageModeShared, mem_class::stream_snapshot);

			if (!buffer)
			{
				return nullptr;
			}

			MTL::Texture* view = make_snapshot_view(buffer, buffer->length());

			if (!view)
			{
				m_resources->defer_release(buffer);
				return nullptr;
			}

			auto* storage = new snapshot_storage{ buffer, view };
			return storage;
		}

		void release(void* storage) override
		{
			if (!storage)
			{
				return;
			}

			auto* slot = static_cast<snapshot_storage*>(storage);

			if (m_resources)
			{
				if (slot->view)
				{
					m_resources->defer_release(slot->view);
				}

				if (slot->buffer)
				{
					m_resources->defer_release(slot->buffer);
				}
			}

			delete slot;
		}

		u64 resource_id(const void* storage) const override
		{
			if (!storage)
			{
				return 0;
			}

			const auto* slot = static_cast<const snapshot_storage*>(storage);
			return slot->view ? slot->view->gpuResourceID()._impl : 0;
		}

		bool copy_guest(u32 address, u32 length, void* storage) override
		{
			if (!storage || !length || !vm::check_addr(address, vm::page_readable, length))
			{
				return false;
			}

			auto* slot = static_cast<snapshot_storage*>(storage);

			if (!slot->buffer || !slot->buffer->contents() || slot->buffer->length() < length)
			{
				return false;
			}

			const u8* source = vm::_ptr<const u8>(address);

			if (!source)
			{
				return false;
			}

			// The bytes are copied here, on the renderer thread, before the
			// snapshot is published as valid.  The ring path is untouched.
			std::memcpy(slot->buffer->contents(), source, length);
			return true;
		}

		u64 fingerprint(u32 address, u32 length) override
		{
			if (!length || !vm::check_addr(address, vm::page_readable, length))
			{
				return 0;
			}

			const u8* source = vm::_ptr<const u8>(address);

			if (!source)
			{
				return 0;
			}

			usz hash = rpcs3::fnv_seed;
			usz offset = 0;

			for (; offset + sizeof(u64) <= length; offset += sizeof(u64))
			{
				u64 word = 0;
				std::memcpy(&word, source + offset, sizeof(word));
				hash = rpcs3::hash64(hash, word);
			}

			for (; offset < length; ++offset)
			{
				hash = rpcs3::hash64(hash, static_cast<u64>(source[offset]));
			}

			return static_cast<u64>(hash);
		}

		bool committed(u32 address, u32 length) override
		{
			return vm::check_addr(address, vm::page_readable, length);
		}

		bool protect_ro(const utils::address_range32& pages) override
		{
			auto& table = rsx::host_page_protection();
			table.acquire(pages, utils::protection::ro);

			// A page another client already blocks for reads cannot be read for
			// the copy.  Release the hold this call took and leave the promotion
			// for a later frame; checking every page keeps a later blocked page
			// from faulting the copy.
			const u32 page_size = static_cast<u32>(utils::get_page_size());

			for (u64 page = pages.start; page <= pages.end; page += page_size)
			{
				if (table.effective(static_cast<u32>(page)) != utils::protection::ro)
				{
					table.release(pages, utils::protection::ro);
					return false;
				}
			}

			return true;
		}

		void unprotect_ro(const utils::address_range32& pages, const utils::address_range32* preserve) override
		{
			auto& table = rsx::host_page_protection();

			if (preserve && preserve->valid() && preserve->overlaps(pages))
			{
				table.release_preserving(pages, utils::protection::ro, *preserve);
				return;
			}

			table.release(pages, utils::protection::ro);
		}

		void flush_pages(u32 address) override
		{
			rsx::mm_flush(address);
		}

		utils::protection effective_protection(u32 page) override
		{
			return rsx::host_page_protection().effective(page);
		}

	private:
		resource_manager* m_resources = nullptr;
	};

	stream_snapshot_cache::stream_snapshot_cache() = default;

	stream_snapshot_cache::~stream_snapshot_cache()
	{
		if (m_core)
		{
			m_core->shutdown();
		}
	}

	void stream_snapshot_cache::init(resource_manager& resources, u64 recommended_working_set)
	{
		if (m_core)
		{
			shutdown();
		}

		m_backend = std::make_unique<stream_snapshot_metal_backend>();
		m_backend->set_resources(&resources);
		m_core = std::make_unique<stream_snapshot_core>(m_backend.get(), recommended_working_set);

		// The cache stays off by default so the ring path remains the
		// production behaviour.
		m_core->set_enabled(false);

		// TODO(excise): level 2; a diagnostic validation run can enable the
		// snapshot cache with the stream-snapshot probe.  Without it the cache
		// stays off.
		m_core->set_enabled(probe::variant("stream-snapshot"));
	}

	void stream_snapshot_cache::shutdown()
	{
		if (!m_core)
		{
			return;
		}

		m_core->shutdown();
		m_backend->set_resources(nullptr);
		m_core.reset();
		m_backend.reset();
	}

	void stream_snapshot_cache::set_enabled(bool enabled)
	{
		if (m_core)
		{
			m_core->set_enabled(enabled);
		}
	}

	bool stream_snapshot_cache::enabled() const
	{
		return m_core && m_core->enabled();
	}

	void stream_snapshot_cache::begin_frame(u64 frame)
	{
		if (!m_core)
		{
			return;
		}

		// The ring has just restarted, so a snapshot that became valid at the
		// end of the previous frame is usable now.
		m_core->begin_frame(frame);
	}

	stream_snapshot_lookup stream_snapshot_cache::lookup(const stream_snapshot_key& key)
	{
		if (!m_core)
		{
			return {};
		}

		const stream_snapshot_lookup result = m_core->lookup(key, m_core->current_frame());

		if (m_core->enabled())
		{
			std::atomic<u64>& counter = result.hit ? stats::get().stream_snapshot_hits : stats::get().stream_snapshot_misses;
			counter.fetch_add(1, std::memory_order_relaxed);
		}

		return result;
	}

	stream_snapshot_observation stream_snapshot_cache::observe(const stream_snapshot_key& key)
	{
		if (!m_core)
		{
			return stream_snapshot_observation::none;
		}

		const bool enabled = m_core->enabled();
		const stream_snapshot_counters before = enabled ? m_core->counters() : stream_snapshot_counters{};
		const stream_snapshot_observation result = m_core->observe(key, m_core->current_frame());

		if (enabled)
		{
			const stream_snapshot_counters after = m_core->counters();
			const auto add_delta = [](std::atomic<u64>& counter, u64 now, u64 was)
			{
				if (now > was)
				{
					counter.fetch_add(now - was, std::memory_order_relaxed);
				}
			};

			add_delta(stats::get().stream_snapshot_copies, after.copies, before.copies);
			add_delta(stats::get().stream_snapshot_evictions, after.evictions, before.evictions);
			add_delta(stats::get().stream_snapshot_demotions, after.demotions, before.demotions);

			if (result == stream_snapshot_observation::promote)
			{
				stats::get().stream_snapshot_promotions.fetch_add(1, std::memory_order_relaxed);
			}
		}

		return result;
	}

	bool stream_snapshot_cache::invalidate_write_address(u32 address)
	{
		if (!m_core || !m_core->enabled())
		{
			return false;
		}

		const stream_snapshot_counters before = m_core->counters();
		const bool invalidated = m_core->invalidate_write_address(address, m_core->current_frame());
		const stream_snapshot_counters after = m_core->counters();

		if (invalidated)
		{
			stats::get().stream_snapshot_invalidations.fetch_add(1, std::memory_order_relaxed);
		}

		if (after.demotions > before.demotions)
		{
			stats::get().stream_snapshot_demotions.fetch_add(after.demotions - before.demotions, std::memory_order_relaxed);
		}

		return invalidated;
	}

	bool stream_snapshot_cache::invalidate_range(const utils::address_range32& range, bool preserve_fault_range)
	{
		if (!m_core || !m_core->enabled())
		{
			return false;
		}

		const stream_snapshot_counters before = m_core->counters();
		const bool invalidated = m_core->invalidate_range(range, m_core->current_frame(), preserve_fault_range);
		const stream_snapshot_counters after = m_core->counters();

		if (invalidated)
		{
			stats::get().stream_snapshot_invalidations.fetch_add(1, std::memory_order_relaxed);
		}

		if (after.demotions > before.demotions)
		{
			stats::get().stream_snapshot_demotions.fetch_add(after.demotions - before.demotions, std::memory_order_relaxed);
		}

		return invalidated;
	}

	stream_snapshot_counters stream_snapshot_cache::counters() const
	{
		return m_core ? m_core->counters() : stream_snapshot_counters{};
	}
} // namespace mtl

#endif // RSX_ENABLE_METAL4
