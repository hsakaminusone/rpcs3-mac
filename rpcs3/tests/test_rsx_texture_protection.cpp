#include "stdafx.h"

#include <gtest/gtest.h>

#include "Emu/RSX/Common/texture_cache_utils.h"
#include "util/vm.hpp"

// The Metal backend's 16 KB host pages are larger than the guest's 4 KB unit.
// A section that covers whole host pages is protected as before; a partial
// section is planned per host page: whole pages are protected, partial edge
// pages start protected and retire to hash-on-use after repeated false-sharing
// faults.

namespace
{
	const u64 s_page = static_cast<u64>(utils::get_page_size());
	constexpr u32 s_base = 0x10000000;

	u32 addr(u64 offset)
	{
		return static_cast<u32>(s_base + offset);
	}

	rsx::address_range32 range(u32 start, u32 end)
	{
		return rsx::address_range32::start_end(start, end);
	}

	struct probe_section
	{
		utils::protection prot = utils::protection::ro;
		rsx::address_range32 locked;
		bool locked_flag = true;

		bool is_locked(bool = false) const { return locked_flag; }
		const rsx::address_range32& get_locked_range() const { return locked; }
		utils::protection get_protection() const { return prot; }
	};

	struct release_plan
	{
		std::vector<rsx::address_range32> to_rw;
		std::vector<rsx::address_range32> to_ro;
	};

	template <typename ForEach>
	release_plan plan_release(const rsx::address_range32& released, const void* self, ForEach&& for_each)
	{
		rsx::address_range_vector32 to_rw, to_ro;
		rsx::plan_released_protection(released, self, std::forward<ForEach>(for_each), to_rw, to_ro);

		release_plan plan;
		for (const auto& r : to_rw)
		{
			if (r.valid()) plan.to_rw.push_back(r);
		}
		for (const auto& r : to_ro)
		{
			if (r.valid()) plan.to_ro.push_back(r);
		}
		return plan;
	}
}

TEST(TextureProtection, AWholeHostPageRangeIsProtected)
{
	const rsx::address_range32 data = range(addr(0), addr(s_page - 1));
	const auto mprotect = rsx::plan_section_mprotect_range(data, data.to_page_range(), true, utils::protection::ro, false);

	EXPECT_EQ(mprotect, data.to_page_range());
}

TEST(TextureProtection, APartialSectionStartsProtectOnWrite)
{
	const rsx::address_range32 data = range(addr(0x1000), addr(0x1FFF));
	const auto mprotect = rsx::plan_section_mprotect_range(data, data.to_page_range(), true, utils::protection::ro, false);

	EXPECT_EQ(mprotect, data.to_page_range());
	EXPECT_FALSE(rsx::host_page_prefers_hash_on_use(data.start));
}

TEST(TextureProtection, AHybridSectionLocksWholePagesAndItsPartialEdges)
{
	const rsx::address_range32 data = range(addr(s_page + 0x100), addr(4 * s_page + 0x200));
	const auto page_range = data.to_page_range();

	EXPECT_EQ(rsx::plan_section_mprotect_range(data, page_range, true, utils::protection::ro, false), page_range);
}

TEST(TextureProtection, APartialEdgeRetiresToHashOnUseAfterRepeatedFalseSharing)
{
	const u32 page_base = addr(0x2000000);
	const rsx::address_range32 data = range(page_base + 0x100, page_base + 0x1FFF);

	ASSERT_FALSE(rsx::host_page_prefers_hash_on_use(data.start));
	EXPECT_EQ(rsx::plan_section_mprotect_range(data, data.to_page_range(), true, utils::protection::ro, false), data.to_page_range());

	for (u32 i = 0; i < 16; ++i)
	{
		rsx::note_false_share_fault(data.start);
	}

	EXPECT_TRUE(rsx::host_page_prefers_hash_on_use(data.start));
	EXPECT_FALSE(rsx::plan_section_mprotect_range(data, data.to_page_range(), true, utils::protection::ro, false).valid());
}

TEST(TextureProtection, RetiringAnEdgeKeepsTheAlignedMiddleProtected)
{
	const u32 base = addr(0x3000000);
	const rsx::address_range32 data = range(base + 0x100, base + 4 * s_page + 0x200);
	const auto page_range = data.to_page_range();

	// Retire the head page and the tail page separately.
	for (u32 i = 0; i < 16; ++i)
	{
		rsx::note_false_share_fault(data.start);
	}

	EXPECT_EQ(rsx::plan_section_mprotect_range(data, page_range, true, utils::protection::ro, false),
		range(base + s_page, static_cast<u32>(base + 5 * s_page - 1)));

	for (u32 i = 0; i < 16; ++i)
	{
		rsx::note_false_share_fault(data.end);
	}

	EXPECT_EQ(rsx::plan_section_mprotect_range(data, page_range, true, utils::protection::ro, false),
		range(base + s_page, static_cast<u32>(base + 4 * s_page - 1)));
}

TEST(TextureProtection, NoAccessProtectionAlwaysLocksTheWholePageRange)
{
	const u32 base = addr(0x4000000);
	const rsx::address_range32 data = range(base + 0x100, base + 0x1FFF);

	for (u32 i = 0; i < 16; ++i)
	{
		rsx::note_false_share_fault(data.start);
	}

	ASSERT_TRUE(rsx::host_page_prefers_hash_on_use(data.start));
	EXPECT_EQ(rsx::plan_section_mprotect_range(data, data.to_page_range(), true, utils::protection::no, false), data.to_page_range());
}

TEST(TextureProtection, TinySectionsHashUnlessNoAccessIsRequired)
{
	const rsx::address_range32 data = range(addr(0x5000000), addr(0x5000FFF));

	EXPECT_FALSE(rsx::plan_section_mprotect_range(data, data.to_page_range(), true, utils::protection::ro, true).valid());
	EXPECT_EQ(rsx::plan_section_mprotect_range(data, data.to_page_range(), true, utils::protection::no, true), data.to_page_range());
}

TEST(TextureProtection, BackendsWithoutTheTraitKeepWholeRangeLocking)
{
	const rsx::address_range32 data = range(addr(0x6000100), addr(0x6001FFF));

	EXPECT_EQ(rsx::plan_section_mprotect_range(data, data.to_page_range(), false, utils::protection::ro, false), data.to_page_range());
}

TEST(TextureProtection, FalseSharingFaultsAreCountedAndPagesRetireOnce)
{
	const u32 page = addr(0x7000000);
	const rsx::section_protection_counters before = rsx::get_section_protection_counters();

	for (u32 i = 0; i < 16; ++i)
	{
		rsx::note_false_share_fault(page + 0x40);
	}

	const rsx::section_protection_counters retired = rsx::get_section_protection_counters();
	EXPECT_EQ(retired.false_share_faults - before.false_share_faults, 16u);
	EXPECT_EQ(retired.hash_on_use_pages - before.hash_on_use_pages, 1u);

	for (u32 i = 0; i < 8; ++i)
	{
		rsx::note_false_share_fault(page + 0x80);
	}

	const rsx::section_protection_counters after = rsx::get_section_protection_counters();
	EXPECT_EQ(after.false_share_faults - retired.false_share_faults, 8u);
	EXPECT_EQ(after.hash_on_use_pages - retired.hash_on_use_pages, 0u);
}

TEST(TextureProtection, ReleasingAPageUnderARoNeighbourKeepsItProtected)
{
	const u32 base = addr(0x8000000);
	const rsx::address_range32 shared_page = range(base, static_cast<u32>(base + s_page - 1));

	probe_section releaser;
	releaser.prot = utils::protection::ro;
	releaser.locked = shared_page;

	// The neighbour still relies on the shared page; shrinking the releaser
	// must leave the page read-only, never rewrite it to rw.
	probe_section neighbour;
	neighbour.prot = utils::protection::ro;
	neighbour.locked = shared_page;

	const release_plan plan = plan_release(shared_page, &releaser, [&](auto&& visit)
	{
		visit(releaser);
		visit(neighbour);
	});

	EXPECT_TRUE(plan.to_rw.empty());
	ASSERT_EQ(plan.to_ro.size(), 1u);
	EXPECT_EQ(plan.to_ro[0], shared_page);
}

TEST(TextureProtection, ReleasingAPageUnderANoNeighbourKeepsItNoAccess)
{
	const u32 base = addr(0x8100000);
	const rsx::address_range32 shared_page = range(base, static_cast<u32>(base + s_page - 1));

	probe_section releaser;
	releaser.prot = utils::protection::ro;
	releaser.locked = shared_page;

	probe_section neighbour;
	neighbour.prot = utils::protection::no;
	neighbour.locked = shared_page;

	const release_plan plan = plan_release(shared_page, &releaser, [&](auto&& visit)
	{
		visit(releaser);
		visit(neighbour);
	});

	EXPECT_TRUE(plan.to_rw.empty());
	EXPECT_TRUE(plan.to_ro.empty());
}

TEST(TextureProtection, AHybridHashFailureReleasesOnlyPagesNoNeighbourHolds)
{
	const u32 base = addr(0x8200000);
	const rsx::address_range32 free_page = range(base, static_cast<u32>(base + s_page - 1));
	const rsx::address_range32 neighbour_page = range(static_cast<u32>(base + s_page), static_cast<u32>(base + 2 * s_page - 1));
	const rsx::address_range32 hybrid_locked_range = range(base, static_cast<u32>(base + 2 * s_page - 1));

	probe_section hybrid;
	hybrid.prot = utils::protection::ro;
	hybrid.locked = hybrid_locked_range;

	probe_section neighbour;
	neighbour.prot = utils::protection::ro;
	neighbour.locked = neighbour_page;

	// A hybrid section that fails its hash drops its whole protected set.  The
	// page shared with a locked neighbour has to stay protected.
	const release_plan plan = plan_release(hybrid_locked_range, &hybrid, [&](auto&& visit)
	{
		visit(hybrid);
		visit(neighbour);
	});

	ASSERT_EQ(plan.to_rw.size(), 1u);
	EXPECT_EQ(plan.to_rw[0], free_page);
	ASSERT_EQ(plan.to_ro.size(), 1u);
	EXPECT_EQ(plan.to_ro[0], neighbour_page);
}
