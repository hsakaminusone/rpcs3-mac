#include "stdafx.h"

#include <gtest/gtest.h>

#include "util/simd.hpp"

#include <cstring>

// The vector floating-point fixup maps every NaN result to the PowerPC default
// NaN. A host whose FP unit can do that itself takes the fixup out of the
// translated code while a vector-only block runs with the mode enabled. That is
// only sound if enabling the mode visibly changes what the hardware returns.

#if defined(ARCH_ARM64)

namespace
{
	u64 read_fpcr()
	{
		u64 cr;
		__asm__ volatile("mrs %0, FPCR" : "=r"(cr));
		return cr;
	}

	struct fpcr_restore
	{
		u64 saved = read_fpcr();
		~fpcr_restore()
		{
			__asm__ volatile("msr FPCR, %0" :: "r"(saved));
		}
	};

	float nan_with_bits(u32 bits)
	{
		float value;
		std::memcpy(&value, &bits, sizeof(value));
		return value;
	}

	u32 bits_of(float value)
	{
		u32 bits;
		std::memcpy(&bits, &value, sizeof(bits));
		return bits;
	}
}

TEST(PpuDefaultNan, BitRoundTrips)
{
	const fpcr_restore restore;

	gv_unset_default_nan();
	EXPECT_EQ(read_fpcr() & 0x200'0000ull, 0u);

	gv_set_default_nan();
	EXPECT_EQ(read_fpcr() & 0x200'0000ull, 0x200'0000ull);

	// Turning the mode off has to leave the rest of the control register alone.
	gv_unset_default_nan();
	EXPECT_EQ(read_fpcr() & 0x200'0000ull, 0u);
}

TEST(PpuDefaultNan, SignalingNanBecomesDefaultNan)
{
	const fpcr_restore restore;

	// A signaling NaN operand is the case the two implementations have to agree
	// on: an ordinary add quiets it and keeps the payload without the mode, and
	// returns the canonical default NaN with it.
	const volatile float snan = nan_with_bits(0x7F80'0001u);
	const volatile float one = 1.0f;

	gv_unset_default_nan();
	const u32 propagated = bits_of(snan + one);
	EXPECT_EQ(propagated & 0x7F80'0000u, 0x7F80'0000u);
	EXPECT_NE(propagated, 0x7FC0'0000u);

	gv_set_default_nan();
	EXPECT_EQ(bits_of(snan + one), 0x7FC0'0000u);

	gv_unset_default_nan();
	EXPECT_EQ(bits_of(snan + one), propagated);
}

TEST(PpuDefaultNan, NegatedArithmeticNanIsNotCanonicalizedByTheMode)
{
	const fpcr_restore restore;

	// vnmsubfp computes -(a*c - b).  Under the default-NaN mode the fused
	// multiply-add returns the canonical positive QNaN for inf*0, but the final
	// negation is not an arithmetic operation: it flips the sign bit to
	// 0xFFC00000.  The translator therefore keeps vnmsubfp out of the
	// default-NaN scope so the explicit fixup after the negation canonicalizes it.
	const volatile float inf = nan_with_bits(0x7F80'0000u);
	const volatile float zero = 0.0f;

	gv_set_default_nan();
	const volatile float product = __builtin_fmaf(inf, zero, zero);
	EXPECT_EQ(bits_of(product), 0x7FC0'0000u);
	EXPECT_EQ(bits_of(-product), 0xFFC0'0000u);

	gv_unset_default_nan();
}

#endif
