#include <gtest/gtest.h>

#include "util/sysinfo.hpp"

// The host core topology is queried once per process.  The SPU watchdog used
// to resolve the performance-core count on every MFC command, which put two
// sysctlbyname calls on the hot path.
TEST(SysInfoTopology, TopologyIsQueriedOnlyOnce)
{
	// Resolve first, then count; a later call must not touch sysctl again.
	const u32 initial = utils::get_core_topology_query_count();
	const u32 performance = utils::get_performance_core_count();
	const u32 efficiency = utils::get_efficiency_core_count();

	EXPECT_EQ(utils::get_core_topology_query_count(), initial);
	EXPECT_EQ(utils::get_performance_core_count(), performance);
	EXPECT_EQ(utils::get_efficiency_core_count(), efficiency);
	EXPECT_EQ(utils::get_core_topology_query_count(), initial);
}
