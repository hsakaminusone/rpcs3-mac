#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLStreamSnapshotPolicy.h"
#include "Utilities/page_protection_table.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
	struct fake_backend final : mtl::stream_snapshot_backend
	{
		struct storage
		{
			u64 id = 0;
			u32 length = 0;
		};

		page_protection_table table;
		std::vector<utils::address_range32> apply_calls;
		std::vector<std::string> events;
		std::unordered_map<u32, u64> fingerprints;
		std::unordered_set<storage*> live;

		u64 alloc_count = 0;
		u64 release_count = 0;
		std::vector<u64> released_resource_ids;
		u64 copy_count = 0;
		u64 fingerprint_count = 0;
		u64 protect_count = 0;
		u64 preserve_count = 0;
		u64 next_id = 1;

		bool alloc_fail = false;
		bool protect_fail = false;
		bool copy_fail = false;
		bool committed_ok = true;
		bool fingerprint_default = 0x12345678;

		fake_backend()
		{
			table.set_apply(
				[this](utils::address_range32 range, utils::protection prot)
				{
					apply_calls.push_back(range);
					events.push_back(prot == utils::protection::rw ? "apply-rw" : "apply-protected");
				});
		}

		~fake_backend() override
		{
			for (storage* item : live)
			{
				delete item;
			}
		}

		void* allocate(u32 length) override
		{
			++alloc_count;
			if (alloc_fail)
			{
				return nullptr;
			}

			auto* item = new storage{next_id++, length};
			live.insert(item);
			return item;
		}

		void release(void* storage_ptr) override
		{
			++release_count;
			auto* item = static_cast<storage*>(storage_ptr);
			released_resource_ids.push_back(item->id * 1000 + 7);
			if (live.erase(item))
			{
				delete item;
			}
		}

		u64 resource_id(const void* storage_ptr) const override
		{
			return static_cast<const storage*>(storage_ptr)->id * 1000 + 7;
		}

		bool copy_guest(u32, u32 length, void* storage_ptr) override
		{
			++copy_count;
			events.push_back("copy");
			static_cast<storage*>(storage_ptr)->length = length;
			return !copy_fail;
		}

		u64 fingerprint(u32 address, u32 length) override
		{
			++fingerprint_count;
			if (const auto found = fingerprints.find(address); found != fingerprints.end())
			{
				return found->second ^ (static_cast<u64>(length) << 32);
			}

			return fingerprint_default ^ address ^ (static_cast<u64>(length) << 32);
		}

		bool committed(u32 address, u32 length) override
		{
			return committed_ok && static_cast<u64>(address) + length <= 0x1'0000'0000ull;
		}

		bool protect_ro(const utils::address_range32& pages) override
		{
			++protect_count;
			events.push_back("protect");
			if (protect_fail)
			{
				return false;
			}

			table.acquire(pages, utils::protection::ro);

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
			events.push_back("unprotect");
			if (preserve)
			{
				++preserve_count;
				table.release_preserving(pages, utils::protection::ro, *preserve);
			}
			else
			{
				table.release(pages, utils::protection::ro);
			}
		}

		void flush_pages(u32) override
		{
			events.push_back("flush");
		}

		utils::protection effective_protection(u32 page) override
		{
			return table.effective(page);
		}
	};

	const u32 s_page = static_cast<u32>(utils::get_page_size());
	const u32 s_address = 0x100000;

	mtl::stream_snapshot_key make_key(u32 address, u32 length, u64 contract)
	{
		return mtl::stream_snapshot_key{address, length, contract};
	}

	mtl::stream_snapshot_key default_key(u32 address = s_address, u32 length = 32 * 1024, u64 contract = 0x55aa)
	{
		return make_key(address, length, contract);
	}

	void promote(mtl::stream_snapshot_core& core, const mtl::stream_snapshot_key& key, u64& frame)
	{
		for (u32 i = 0; i < mtl::stream_snapshot_promotion_frames; ++i)
		{
			++frame;
			core.observe(key, frame);
		}
	}

	TEST(StreamSnapshotPolicy, CapBandsFollowTheWorkingSet)
	{
		EXPECT_EQ(mtl::stream_snapshot_cap_for(0), 256ull << 20);
		EXPECT_EQ(mtl::stream_snapshot_cap_for(8ull << 30), 64ull << 20);
		EXPECT_EQ(mtl::stream_snapshot_cap_for((8ull << 30) + 1), 256ull << 20);
		EXPECT_EQ(mtl::stream_snapshot_cap_for(16ull << 30), 256ull << 20);
	}

	TEST(StreamSnapshotPolicy, PromotesAfterThreeConsecutiveFrames)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		EXPECT_FALSE(core.lookup(key, ++frame).hit);
		EXPECT_EQ(core.observe(key, frame), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, ++frame), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(backend.copy_count, 0u);
		EXPECT_EQ(core.observe(key, ++frame), mtl::stream_snapshot_observation::promote);

		const auto hit = core.lookup(key, frame);
		EXPECT_TRUE(hit.hit);
		EXPECT_NE(hit.resource_id, 0u);
		EXPECT_EQ(hit.offset, 0u);
		EXPECT_EQ(backend.copy_count, 1u);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::ro);
	}

	TEST(StreamSnapshotPolicy, FrameGapAndContentChangeResetProbation)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();

		EXPECT_EQ(core.observe(key, 1), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, 3), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, 4), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, 5), mtl::stream_snapshot_observation::promote);

		fake_backend backend2;
		mtl::stream_snapshot_core core2(&backend2, 8ull << 30);
		const auto key2 = default_key(s_address + 0x10000);
		backend2.fingerprints[key2.address] = 1;

		EXPECT_EQ(core2.observe(key2, 1), mtl::stream_snapshot_observation::probation);
		backend2.fingerprints[key2.address] = 2;
		EXPECT_EQ(core2.observe(key2, 2), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core2.observe(key2, 3), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core2.observe(key2, 4), mtl::stream_snapshot_observation::promote);
	}

	TEST(StreamSnapshotPolicy, MultipleDrawsInOneFrameDoNotAdvanceProbation)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();

		EXPECT_EQ(core.observe(key, 1), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, 1), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, 2), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, 3), mtl::stream_snapshot_observation::promote);
		EXPECT_EQ(backend.copy_count, 1u);
	}

	TEST(StreamSnapshotPolicy, SmallRangesNeverPromote)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key(s_address, mtl::stream_snapshot_min_bytes - 1);

		for (u64 frame = 1; frame <= 10; ++frame)
		{
			EXPECT_EQ(core.observe(key, frame), mtl::stream_snapshot_observation::none);
		}

		EXPECT_EQ(backend.alloc_count, 0u);
		EXPECT_EQ(backend.protect_count, 0u);
		EXPECT_EQ(backend.copy_count, 0u);
		EXPECT_EQ(backend.fingerprint_count, 0u);
	}

	TEST(StreamSnapshotPolicy, ValidLookupSkipsHashCopyAndAllocation)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		promote(core, key, frame);
		const u64 fingerprints_before = backend.fingerprint_count;
		const u64 copies_before = backend.copy_count;
		const u64 allocs_before = backend.alloc_count;

		const auto hit = core.lookup(key, ++frame);
		EXPECT_TRUE(hit.hit);
		EXPECT_EQ(backend.fingerprint_count, fingerprints_before);
		EXPECT_EQ(backend.copy_count, copies_before);
		EXPECT_EQ(backend.alloc_count, allocs_before);

		// A miss uses the ring and the next three consecutive frames are
		// needed again after an invalidation.
		EXPECT_TRUE(core.invalidate_write_address(s_address + 42, frame));
		EXPECT_FALSE(core.lookup(key, ++frame).hit);
		EXPECT_EQ(core.observe(key, frame), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, ++frame), mtl::stream_snapshot_observation::probation);
		EXPECT_EQ(core.observe(key, ++frame), mtl::stream_snapshot_observation::promote);
	}

	TEST(StreamSnapshotPolicy, PromotionOrderProtectsThenFlushesThenCopies)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		promote(core, key, frame);
		const auto find = [&](const char* event)
		{
			return std::find(backend.events.begin(), backend.events.end(), event);
		};

		const auto protect = find("protect");
		const auto flush = find("flush");
		const auto copy = find("copy");
		ASSERT_NE(protect, backend.events.end());
		ASSERT_NE(flush, backend.events.end());
		ASSERT_NE(copy, backend.events.end());
		EXPECT_LT(protect, flush);
		EXPECT_LT(flush, copy);
	}

	TEST(StreamSnapshotPolicy, CopyFailureReleasesHoldsAndFallsBack)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		promote(core, key, frame);
		core.invalidate_write_address(s_address, frame);

		backend.copy_fail = true;
		mtl::stream_snapshot_observation result = mtl::stream_snapshot_observation::probation;
		for (u32 i = 0; i < mtl::stream_snapshot_promotion_frames; ++i)
		{
			result = core.observe(key, ++frame);
		}
		EXPECT_EQ(result, mtl::stream_snapshot_observation::none);
		EXPECT_FALSE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
		EXPECT_GT(backend.release_count, 0u);
	}

	TEST(StreamSnapshotPolicy, ProtectionFailureLeavesNoHoldOrBuffer)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		backend.protect_fail = true;
		promote(core, key, frame);

		EXPECT_FALSE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.copy_count, 0u);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
		EXPECT_EQ(backend.release_count, 1u);
	}

	TEST(StreamSnapshotPolicy, WriteInvalidationReleasesPagesButKeepsBuffer)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		promote(core, key, frame);
		const u64 allocs_before = backend.alloc_count;
		const u64 releases_before = backend.release_count;

		EXPECT_TRUE(core.invalidate_write_address(s_address + 123, ++frame));
		EXPECT_FALSE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
		EXPECT_EQ(backend.release_count, releases_before);
		EXPECT_EQ(backend.alloc_count, allocs_before);

		promote(core, key, frame);
		EXPECT_TRUE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.alloc_count, allocs_before);
	}

	TEST(StreamSnapshotPolicy, SharedPageFaultInvalidatesEverySnapshotOnThePage)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const u32 length = std::max<u32>(mtl::stream_snapshot_min_bytes, 3 * s_page);
		const auto left = make_key(s_address, length, 1);
		const auto right = make_key(s_address + s_page, length, 2);
		u64 frame = 0;

		promote(core, left, frame);
		promote(core, right, frame);
		ASSERT_TRUE(core.lookup(left, frame).hit);
		ASSERT_TRUE(core.lookup(right, frame).hit);
		const u64 releases_before = backend.release_count;

		EXPECT_TRUE(core.invalidate_write_address(s_address + s_page, ++frame));
		EXPECT_FALSE(core.lookup(left, frame).hit);
		EXPECT_FALSE(core.lookup(right, frame).hit);
		EXPECT_EQ(backend.release_count, releases_before);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
		EXPECT_EQ(backend.effective_protection(s_address + s_page), utils::protection::rw);
		EXPECT_EQ(backend.effective_protection(s_address + 2 * s_page), utils::protection::rw);
	}

	TEST(StreamSnapshotPolicy, SnapshotReadHoldDoesNotOverrideATextureHold)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		const auto pages = mtl::stream_snapshot_core::page_range_of(key);
		u64 frame = 0;

		promote(core, key, frame);
		EXPECT_TRUE(core.lookup(key, frame).hit);
		backend.table.acquire(pages, utils::protection::no);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::no);

		EXPECT_TRUE(core.invalidate_range(utils::address_range32::start_length(key.address, key.length), frame, false));
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::no);

		backend.table.release(pages, utils::protection::no);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
	}

	TEST(StreamSnapshotPolicy, PromotionDelayedWhenAnotherClientHoldsNoAccess)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		const auto pages = mtl::stream_snapshot_core::page_range_of(key);
		u64 frame = 0;

		backend.table.acquire(pages, utils::protection::no);
		promote(core, key, frame);

		EXPECT_FALSE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.copy_count, 0u);
		EXPECT_EQ(backend.alloc_count, backend.release_count);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::no);

		// Releasing the other hold must return the page to read/write: the
		// failed attempt must not leave its own read-only hold behind.
		backend.table.release(pages, utils::protection::no);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);

		promote(core, key, frame);
		EXPECT_TRUE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::ro);
	}

	TEST(StreamSnapshotPolicy, PromotionDelayedWhenALaterPageIsBlocked)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const u32 length = std::max<u32>(mtl::stream_snapshot_min_bytes, 2 * s_page);
		const auto key = make_key(s_address, length, 7);
		const auto blocked = utils::address_range32::start_length(s_address + s_page, s_page);
		u64 frame = 0;

		backend.table.acquire(blocked, utils::protection::no);
		promote(core, key, frame);

		EXPECT_FALSE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.copy_count, 0u);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
		EXPECT_EQ(backend.effective_protection(s_address + s_page), utils::protection::no);

		backend.table.release(blocked, utils::protection::no);
		EXPECT_EQ(backend.effective_protection(s_address + s_page), utils::protection::rw);
	}

	TEST(StreamSnapshotPolicy, SharedFaultIsNotHandledWhileAnotherClientHoldsThePage)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		const auto pages = mtl::stream_snapshot_core::page_range_of(key);
		u64 frame = 0;

		promote(core, key, frame);
		backend.table.acquire(pages, utils::protection::no);

		EXPECT_FALSE(core.invalidate_write_address(s_address, ++frame));
		EXPECT_FALSE(core.lookup(key, frame).hit);

		backend.table.release(pages, utils::protection::no);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
	}

	TEST(StreamSnapshotPolicy, UnmapInvalidationUsesReleasePreserving)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		promote(core, key, frame);
		backend.apply_calls.clear();
		backend.preserve_count = 0;

		EXPECT_TRUE(core.invalidate_range(utils::address_range32::start_length(key.address, key.length), ++frame, true));
		EXPECT_EQ(backend.preserve_count, 1u);
		EXPECT_TRUE(backend.apply_calls.empty());
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
	}

	TEST(StreamSnapshotPolicy, DemotesAfterThreeInvalidationsWithinWindow)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		frame = 97;
		promote(core, key, frame);
		ASSERT_EQ(frame, 100u);
		EXPECT_TRUE(core.invalidate_write_address(s_address, 100));

		frame = 126;
		promote(core, key, frame);
		EXPECT_TRUE(core.lookup(key, frame).hit);
		EXPECT_TRUE(core.invalidate_write_address(s_address, 130));

		frame = 156;
		promote(core, key, frame);
		EXPECT_TRUE(core.lookup(key, frame).hit);
		EXPECT_TRUE(core.invalidate_write_address(s_address, 160));
		EXPECT_EQ(core.counters().demotions, 1u);
		EXPECT_EQ(core.observe(key, 161), mtl::stream_snapshot_observation::demoted);
		EXPECT_FALSE(core.lookup(key, 162).hit);

		const u64 protect_before = backend.protect_count;
		EXPECT_EQ(core.observe(key, 163), mtl::stream_snapshot_observation::demoted);
		EXPECT_EQ(backend.protect_count, protect_before);
	}

	TEST(StreamSnapshotPolicy, InvalidationsOlderThanSixtyFramesDoNotAccumulate)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		frame = 97;
		promote(core, key, frame);
		ASSERT_EQ(frame, 100u);
		EXPECT_TRUE(core.invalidate_write_address(s_address, 100));

		frame = 158;
		promote(core, key, frame);
		ASSERT_EQ(frame, 161u);
		EXPECT_TRUE(core.lookup(key, frame).hit);
		EXPECT_TRUE(core.invalidate_write_address(s_address, 161));

		frame = 161;
		promote(core, key, frame);
		EXPECT_TRUE(core.lookup(key, frame).hit);
		EXPECT_TRUE(core.invalidate_write_address(s_address, 190));

		EXPECT_EQ(core.counters().demotions, 0u);
		EXPECT_EQ(core.observe(key, 191), mtl::stream_snapshot_observation::probation);
	}

	TEST(StreamSnapshotPolicy, LruEvictsOldestUseAndRespectsTheSmallDeviceCap)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		EXPECT_EQ(core.cap(), 64ull << 20);

		constexpr u32 length = 16u << 20;
		std::array<mtl::stream_snapshot_key, 5> keys{};
		for (u32 index = 0; index < keys.size(); ++index)
		{
			keys[index] = make_key(s_address + index * (32u << 20), length, index);
		}

		for (u32 index = 0; index < 4; ++index)
		{
			for (u64 frame = 1; frame <= 3; ++frame)
			{
				core.observe(keys[index], frame);
			}
		}

		EXPECT_EQ(core.charged_bytes(), 64ull << 20);
		ASSERT_TRUE(core.lookup(keys[0], 10).hit);
		const u64 first_id = core.lookup(keys[0], 10).resource_id;
		ASSERT_TRUE(core.lookup(keys[1], 11).hit);
		ASSERT_TRUE(core.lookup(keys[2], 12).hit);
		ASSERT_TRUE(core.lookup(keys[3], 13).hit);

		for (u64 frame = 14; frame <= 16; ++frame)
		{
			core.observe(keys[4], frame);
		}

		EXPECT_EQ(core.counters().evictions, 1u);
		EXPECT_EQ(core.charged_bytes(), 64ull << 20);
		EXPECT_FALSE(core.lookup(keys[0], 17).hit);
		EXPECT_TRUE(core.lookup(keys[4], 17).hit);
		EXPECT_EQ(backend.release_count, 1u);
		ASSERT_EQ(backend.released_resource_ids.size(), 1u);
		EXPECT_EQ(backend.released_resource_ids[0], first_id);
	}

	TEST(StreamSnapshotPolicy, LargeDeviceCapIsQuarterGigabyte)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 16ull << 30);
		EXPECT_EQ(core.cap(), 256ull << 20);
	}

	TEST(StreamSnapshotPolicy, ShutdownReleasesOwnHoldsAndStorageOnly)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		const auto pages = mtl::stream_snapshot_core::page_range_of(key);
		u64 frame = 0;

		backend.table.acquire(pages, utils::protection::no);
		promote(core, key, frame);
		core.shutdown();

		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::no);
		EXPECT_EQ(backend.release_count, 1u);
		backend.table.release(pages, utils::protection::no);
		EXPECT_EQ(backend.effective_protection(s_address), utils::protection::rw);
		EXPECT_FALSE(core.lookup(key, frame).hit);
	}

	TEST(StreamSnapshotPolicy, DisabledGateIsANoOp)
	{
		fake_backend backend;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		core.set_enabled(false);
		const auto key = default_key();
		u64 frame = 0;

		promote(core, key, frame);
		EXPECT_FALSE(core.lookup(key, frame).hit);
		EXPECT_FALSE(core.invalidate_write_address(s_address, frame));
		EXPECT_EQ(backend.alloc_count, 0u);
		EXPECT_EQ(backend.protect_count, 0u);
		EXPECT_EQ(backend.copy_count, 0u);
		EXPECT_EQ(backend.fingerprint_count, 0u);
		EXPECT_EQ(backend.table.blocked_pages(), 0u);
	}

	TEST(StreamSnapshotPolicy, UncommittedRangeNeverPromotes)
	{
		fake_backend backend;
		backend.committed_ok = false;
		mtl::stream_snapshot_core core(&backend, 8ull << 30);
		const auto key = default_key();
		u64 frame = 0;

		promote(core, key, frame);
		EXPECT_FALSE(core.lookup(key, frame).hit);
		EXPECT_EQ(backend.alloc_count, 0u);
		EXPECT_EQ(backend.copy_count, 0u);
	}
}
