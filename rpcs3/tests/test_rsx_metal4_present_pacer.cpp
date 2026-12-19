#include <gtest/gtest.h>

#include "Emu/RSX/MTL/MTLPresentPacer.h"

#ifdef RSX_ENABLE_METAL4

TEST(MTLPresentPacer, ThirtyFpsOnA120HzPanelHoldsJustUnderOneFramePeriod)
{
	mtl::present_pacer pacer;
	pacer.configure(30.0, 120.0, true);

	EXPECT_TRUE(pacer.active());

	const mtl::present_pacer::stats state = pacer.snapshot();
	EXPECT_DOUBLE_EQ(state.target_period, 1.0 / 30.0);
	EXPECT_DOUBLE_EQ(state.refresh_period, 1.0 / 120.0);
	EXPECT_GT(state.duration, 0.0);
	EXPECT_LT(state.duration, state.target_period);
	EXPECT_NEAR(state.duration, 1.0 / 30.0 - (1.0 / 120.0) * 0.25, 1e-9);
}

TEST(MTLPresentPacer, ReconfiguringWithTheSameRatesPreservesAdaptedState)
{
	mtl::present_pacer pacer;
	pacer.configure(30.0, 120.0, true);

	pacer.observe_presented(100.0);
	pacer.observe_presented(100.0 + 1.0 / 60.0);
	const mtl::present_pacer::stats adapted = pacer.snapshot();
	ASSERT_GT(adapted.samples, 0u);
	ASSERT_GT(adapted.duration, 1.0 / 30.0 - (1.0 / 120.0) * 0.25);

	// The present path re-applies the same configuration every frame.
	pacer.configure(30.0, 120.0, true);
	const mtl::present_pacer::stats again = pacer.snapshot();
	EXPECT_EQ(again.samples, adapted.samples);
	EXPECT_DOUBLE_EQ(again.duration, adapted.duration);
	EXPECT_DOUBLE_EQ(again.average_interval, adapted.average_interval);

	// A real change resets the controller and recomputes the hold.
	pacer.configure(60.0, 120.0, true);
	const mtl::present_pacer::stats changed = pacer.snapshot();
	EXPECT_EQ(changed.samples, 0u);
	EXPECT_DOUBLE_EQ(changed.target_period, 1.0 / 60.0);
	EXPECT_NEAR(changed.duration, 1.0 / 60.0 - (1.0 / 120.0) * 0.25, 1e-9);
}

TEST(MTLPresentPacer, PresentedTimeClosesTheLoop)
{
	mtl::present_pacer pacer;
	pacer.configure(30.0, 120.0, true);

	const f64 initial = pacer.minimum_duration();
	const f64 period = 1.0 / 30.0;

	pacer.observe_presented(100.0);
	pacer.observe_presented(100.0 + period);
	pacer.observe_presented(100.0 + period * 2.0);

	const mtl::present_pacer::stats state = pacer.snapshot();
	EXPECT_EQ(state.samples, 2u);
	EXPECT_NEAR(state.last_interval, period, 1e-6);
	EXPECT_NEAR(state.average_interval, period, 1e-6);
	EXPECT_NEAR(pacer.minimum_duration(), initial, 1e-9);
}

TEST(MTLPresentPacer, TooFastRaisesTheHoldDuration)
{
	mtl::present_pacer pacer;
	pacer.configure(30.0, 120.0, true);

	const f64 initial = pacer.minimum_duration();
	pacer.observe_presented(100.0);
	pacer.observe_presented(100.0 + 1.0 / 60.0);

	EXPECT_GT(pacer.minimum_duration(), initial);
	EXPECT_LE(pacer.minimum_duration(), 1.0 / 30.0);
}

TEST(MTLPresentPacer, AMissedSlotLowersTheHoldDuration)
{
	mtl::present_pacer pacer;
	pacer.configure(30.0, 120.0, true);

	const f64 initial = pacer.minimum_duration();
	pacer.observe_presented(100.0);
	pacer.observe_presented(100.0 + 1.0 / 15.0);

	EXPECT_LT(pacer.minimum_duration(), initial);
	EXPECT_GT(pacer.minimum_duration(), 0.0);
}

TEST(MTLPresentPacer, DriftNudgesStayWithinTheTargetWindow)
{
	mtl::present_pacer pacer;
	pacer.configure(30.0, 120.0, true);

	const f64 target = 1.0 / 30.0;
	const f64 refresh = 1.0 / 120.0;
	const f64 floor = target - refresh * 0.5;
	const f64 ceiling = target - refresh * 0.125;

	// A steady run of too-early presents raises the hold and clamps at the
	// ceiling rather than growing past the target period.
	f64 t = 100.0;
	pacer.observe_presented(t);

	for (u32 i = 0; i < 64; ++i)
	{
		t += target - refresh;
		pacer.observe_presented(t);
		EXPECT_LE(pacer.minimum_duration(), ceiling);
	}

	EXPECT_NEAR(pacer.minimum_duration(), ceiling, 1e-9);
	EXPECT_GT(pacer.snapshot().samples, 0u);

	// A run of late presents lowers it back toward, but never below, the floor.
	for (u32 i = 0; i < 64; ++i)
	{
		t += target + refresh;
		pacer.observe_presented(t);
		EXPECT_GE(pacer.minimum_duration(), floor);
	}

	EXPECT_NEAR(pacer.minimum_duration(), floor, 1e-9);
}

TEST(MTLPresentPacer, DisabledAndInvalidRatesDoNotPace)
{
	mtl::present_pacer pacer;
	pacer.configure(30.0, 120.0, false);
	EXPECT_FALSE(pacer.active());
	EXPECT_DOUBLE_EQ(pacer.minimum_duration(), 0.0);

	// Presented samples are ignored while pacing is off.
	pacer.observe_presented(100.0);
	pacer.observe_presented(100.0 + 1.0 / 60.0);
	EXPECT_EQ(pacer.snapshot().samples, 0u);
	EXPECT_DOUBLE_EQ(pacer.minimum_duration(), 0.0);

	// Turning pacing back on starts from a clean controller.
	pacer.configure(30.0, 120.0, true);
	EXPECT_TRUE(pacer.active());
	EXPECT_EQ(pacer.snapshot().samples, 0u);
	EXPECT_NEAR(pacer.minimum_duration(), 1.0 / 30.0 - (1.0 / 120.0) * 0.25, 1e-9);
	pacer.configure(30.0, 120.0, false);
	EXPECT_FALSE(pacer.active());
	EXPECT_DOUBLE_EQ(pacer.minimum_duration(), 0.0);

	pacer.configure(0.0, 120.0, true);
	EXPECT_FALSE(pacer.active());
	EXPECT_DOUBLE_EQ(pacer.minimum_duration(), 0.0);

	pacer.configure(30.0, 0.0, true);
	EXPECT_FALSE(pacer.active());
	EXPECT_DOUBLE_EQ(pacer.minimum_duration(), 0.0);
}

#endif // RSX_ENABLE_METAL4
