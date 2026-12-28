#include <gtest/gtest.h>

#include "Utilities/page_protection_table.h"

#include <vector>

namespace
{
	struct applied
	{
		utils::address_range32 range;
		utils::protection prot;
	};

	const u32 s_page = static_cast<u32>(utils::get_page_size());

	utils::address_range32 range(u32 page, u32 count = 1)
	{
		return utils::address_range32::start_length(page * s_page, count * s_page);
	}
}

TEST(PageProtectionTable, AcquireAndReleaseFollowCounts)
{
	std::vector<applied> calls;
	page_protection_table table([&](utils::address_range32 r, utils::protection p) { calls.push_back({ r, p }); });

	const auto pages = range(8, 2);

	table.acquire(pages, utils::protection::ro);
	EXPECT_EQ(table.effective(8 * s_page), utils::protection::ro);
	ASSERT_EQ(calls.size(), 1u);
	EXPECT_EQ(calls[0].range, pages);
	EXPECT_EQ(calls[0].prot, utils::protection::ro);

	// A second reader does not change the effective protection.
	table.acquire(pages, utils::protection::ro);
	EXPECT_EQ(calls.size(), 1u);

	// One writer block dominates the readers.
	table.acquire(pages, utils::protection::no);
	EXPECT_EQ(table.effective((8 + 1) * s_page), utils::protection::no);
	ASSERT_EQ(calls.size(), 2u);
	EXPECT_EQ(calls[1].prot, utils::protection::no);

	table.release(pages, utils::protection::no);
	EXPECT_EQ(table.effective(8 * s_page), utils::protection::ro);
	ASSERT_EQ(calls.size(), 3u);
	EXPECT_EQ(calls[2].prot, utils::protection::ro);

	table.release(pages, utils::protection::ro);
	EXPECT_EQ(table.effective(8 * s_page), utils::protection::ro);
	EXPECT_EQ(calls.size(), 3u);

	table.release(pages, utils::protection::ro);
	EXPECT_EQ(table.effective(8 * s_page), utils::protection::rw);
	ASSERT_EQ(calls.size(), 4u);
	EXPECT_EQ(calls[3].prot, utils::protection::rw);
	EXPECT_EQ(table.blocked_pages(), 0u);
}

TEST(PageProtectionTable, ChangeDoesNotPassThroughTheOldValue)
{
	std::vector<applied> calls;
	page_protection_table table([&](utils::address_range32 r, utils::protection p) { calls.push_back({ r, p }); });

	const auto pages = range(4, 3);
	table.acquire(pages, utils::protection::ro);
	calls.clear();

	table.change(pages, utils::protection::ro, utils::protection::no);
	ASSERT_EQ(calls.size(), 1u);
	EXPECT_EQ(calls[0].range, pages);
	EXPECT_EQ(calls[0].prot, utils::protection::no);
	EXPECT_EQ(table.effective(5 * s_page), utils::protection::no);
}

TEST(PageProtectionTable, AdjacentPagesWithTheSameResultAreOneCall)
{
	std::vector<applied> calls;
	page_protection_table table([&](utils::address_range32 r, utils::protection p) { calls.push_back({ r, p }); });

	table.acquire(range(1, 1), utils::protection::ro);
	table.acquire(range(2, 1), utils::protection::ro);
	table.acquire(range(3, 1), utils::protection::ro);
	calls.clear();

	table.release(range(1, 3), utils::protection::ro);
	ASSERT_EQ(calls.size(), 1u);
	EXPECT_EQ(calls[0].range, range(1, 3));
	EXPECT_EQ(calls[0].prot, utils::protection::rw);
}

TEST(PageProtectionTable, UnheldReleaseDoesNotUnderflow)
{
	std::vector<applied> calls;
	page_protection_table table([&](utils::address_range32 r, utils::protection p) { calls.push_back({ r, p }); });

	table.release(range(16, 2), utils::protection::no);
	EXPECT_TRUE(calls.empty());
	EXPECT_EQ(table.effective(16 * s_page), utils::protection::rw);
	EXPECT_EQ(table.blocked_pages(), 0u);

	table.acquire(range(16, 2), utils::protection::ro);
	table.release(range(16, 2), utils::protection::no);
	EXPECT_EQ(table.effective(16 * s_page), utils::protection::ro);
	EXPECT_EQ(table.blocked_pages(), 2u);
}

TEST(PageProtectionTable, WholePagesAreUsedForUnalignedRanges)
{
	std::vector<applied> calls;
	page_protection_table table([&](utils::address_range32 r, utils::protection p) { calls.push_back({ r, p }); });

	const utils::address_range32 bytes = utils::address_range32::start_end(10 * s_page + 100, 11 * s_page + 200);
	table.acquire(bytes, utils::protection::ro);

	ASSERT_EQ(calls.size(), 1u);
	EXPECT_EQ(calls[0].range, utils::address_range32::start_length(10 * s_page, 2 * s_page));
	EXPECT_EQ(table.effective(11 * s_page + 150), utils::protection::ro);
}

TEST(PageProtectionTable, ResetForgetsEveryHold)
{
	page_protection_table table;
	table.acquire(range(20, 4), utils::protection::no);
	EXPECT_EQ(table.blocked_pages(), 4u);

	table.reset();
	EXPECT_EQ(table.blocked_pages(), 0u);
	EXPECT_EQ(table.effective(20 * s_page), utils::protection::rw);
}

TEST(PageProtectionTable, ReleasePreservingForgetsHoldsWithoutTouchingPreservedPages)
{
	std::vector<applied> calls;
	page_protection_table table([&](utils::address_range32 r, utils::protection p) { calls.push_back({ r, p }); });

	const auto all = range(30, 3);
	const auto keep = range(31, 1);

	table.acquire(all, utils::protection::no);
	calls.clear();

	table.release_preserving(all, utils::protection::no, keep);
	EXPECT_EQ(table.effective(30 * s_page), utils::protection::rw);
	EXPECT_EQ(table.effective(31 * s_page), utils::protection::rw);
	EXPECT_EQ(table.blocked_pages(), 0u);

	ASSERT_EQ(calls.size(), 2u);
	EXPECT_EQ(calls[0].range, range(30, 1));
	EXPECT_EQ(calls[0].prot, utils::protection::rw);
	EXPECT_EQ(calls[1].range, range(32, 1));
	EXPECT_EQ(calls[1].prot, utils::protection::rw);
}
