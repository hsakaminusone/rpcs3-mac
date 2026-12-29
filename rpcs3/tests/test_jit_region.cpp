#include <gtest/gtest.h>

#include "Utilities/jit_region.h"

#include <cstring>
#include <thread>
#include <vector>

#if defined(__APPLE__) && defined(ARCH_ARM64)
#include "Utilities/JIT.h"
#include "util/vm.hpp"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif

// C7-1: a hardened runtime allows one MAP_JIT region.  Every JIT user takes a
// block from the same reservation, and a released block is reused in place.
TEST(JitRegion, OneReservationForAllBlocks)
{
	EXPECT_TRUE(jit_region::base() != nullptr);
	EXPECT_GE(jit_region::reserved_bytes(), jit_region::runtime_bytes + jit_region::global_runtime_bytes);
	EXPECT_EQ(jit_region::reservation_count(), 1u);
}

TEST(JitRegion, ModuleBlocksComeFromTheOneRegionAndReuse)
{
	u8* const base = jit_region::base();
	ASSERT_NE(base, nullptr);

	u8* first = jit_region::reserve_block(jit_region::module_block_bytes);
	u8* second = jit_region::reserve_block(jit_region::module_block_bytes);
	ASSERT_NE(first, nullptr);
	ASSERT_NE(second, nullptr);
	EXPECT_NE(first, second);
	EXPECT_GE(first, base);
	EXPECT_LE(first + jit_region::module_block_bytes, base + jit_region::reserved_bytes());
	EXPECT_GE(second, base);
	EXPECT_LE(second + jit_region::module_block_bytes, base + jit_region::reserved_bytes());

	jit_region::release_block(first, jit_region::module_block_bytes);
	u8* reused = jit_region::reserve_block(jit_region::module_block_bytes);
	EXPECT_EQ(reused, first);

	EXPECT_EQ(jit_region::reservation_count(), 1u);

	jit_region::release_block(reused, jit_region::module_block_bytes);
	jit_region::release_block(second, jit_region::module_block_bytes);
}

#if defined(__APPLE__) && defined(ARCH_ARM64)
namespace
{
	bool region_is_wx(u8* base, usz size)
	{
		constexpr vm_prot_t target = VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXECUTE;
		mach_vm_address_t address = reinterpret_cast<u64>(base);
		const u64 end = address + size;

		while (address < end)
		{
			mach_vm_size_t region_size = 0;
			vm_region_basic_info_data_64_t info{};
			mach_msg_type_number_t info_count = VM_REGION_BASIC_INFO_COUNT_64;
			mach_port_t object_name = MACH_PORT_NULL;

			const kern_return_t kr = mach_vm_region(mach_task_self(), &address, &region_size,
				VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&info), &info_count, &object_name);

			if (object_name != MACH_PORT_NULL)
			{
				mach_port_deallocate(mach_task_self(), object_name);
			}

			if (kr != KERN_SUCCESS || !region_size || (info.protection & target) != target)
			{
				return false;
			}

			address += region_size;
		}

		return true;
	}
}

// A MAP_JIT page can become writable and executable only once on Apple
// silicon.  A block reused after an unload has a published prefix; committing
// a larger range must publish the untouched tail instead of failing the whole
// range with EACCES.
TEST(JitRegion, ReusedBlockGrowsWxCommit)
{
	const usz page_size = static_cast<usz>(utils::get_page_size());
	const usz block_size = page_size * 4;

	u8* block = jit_region::reserve_block(block_size);
	ASSERT_NE(block, nullptr);

	utils::memory_commit(block, page_size, utils::protection::wx);
	EXPECT_TRUE(region_is_wx(block, page_size));

	jit_region::release_block(block, block_size);
	u8* reused = jit_region::reserve_block(block_size);
	ASSERT_EQ(reused, block);

	// The range mixes a published page with reserved pages; committing it
	// again after it is complete must also be a no-op.
	utils::memory_commit(reused, block_size, utils::protection::wx);
	utils::memory_commit(reused, block_size, utils::protection::wx);

	{
		jit_write_guard guard;
		std::memset(reused, 0xA5, block_size);
	}

	EXPECT_TRUE(region_is_wx(reused, block_size));
	jit_region::release_block(reused, block_size);
}

TEST(JitRegion, ConcurrentWxCommitsOnReusedBlock)
{
	const usz page_size = static_cast<usz>(utils::get_page_size());
	const usz block_size = page_size * 4;

	u8* block = jit_region::reserve_block(block_size);
	ASSERT_NE(block, nullptr);

	utils::memory_commit(block, block_size, utils::protection::wx);
	jit_region::release_block(block, block_size);

	u8* reused = jit_region::reserve_block(block_size);
	ASSERT_EQ(reused, block);

	std::vector<std::thread> workers;
	for (usz pages = 1; pages <= 4; pages++)
	{
		workers.emplace_back([reused, page_size, pages]
		{
			utils::memory_commit(reused, page_size * pages, utils::protection::wx);
		});
	}

	for (std::thread& worker : workers)
	{
		worker.join();
	}

	EXPECT_TRUE(region_is_wx(reused, block_size));
	jit_region::release_block(reused, block_size);
}
#endif
