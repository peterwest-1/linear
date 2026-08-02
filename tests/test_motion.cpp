#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "motion_smoother.h"

// The smoother sits between the optimiser and the vertex buffer, which makes its most
// important property a negative one: with the effect off it must be exactly the
// identity, because that is the path every existing run takes and nothing about a
// cosmetic feature should be able to move a fitted segment by a float.

namespace
{
    Line segment(float x0, float y0, float x1, float y1, bool active = true)
    {
        Line l;
        l.x0 = x0;
        l.y0 = y0;
        l.x1 = x1;
        l.y1 = y1;
        l.active = active;
        return l;
    }

    // A smoother already holding `start`, so tests can exercise the easing path rather
    // than the first-frame snap.
    MotionSmoother seeded(const std::vector<Line> &start, float tau, float snap)
    {
        MotionSmoother s;
        s.setTau(tau);
        s.setSnapDistance(snap);
        s.advance(start, 1.0f / 60.0f); // first advance snaps; it has nothing to ease from
        return s;
    }
}

TEST(Motion, DisabledIsTheIdentity)
{
    const std::vector<Line> lines{segment(10.0f, 20.0f, 30.0f, 40.0f)};

    MotionSmoother s;
    s.setTau(0.0f);

    const std::vector<Line> &out = s.advance(lines, 1.0f / 60.0f);

    // Not merely equal -- the caller's own vector, so the effect costs nothing at all
    // when it is switched off.
    EXPECT_EQ(&out, &lines);
}

TEST(Motion, FirstFrameSnaps)
{
    const std::vector<Line> lines{segment(10.0f, 20.0f, 30.0f, 40.0f)};

    MotionSmoother s;
    s.setTau(0.2f);
    s.setSnapDistance(1000.0f);

    const std::vector<Line> &out = s.advance(lines, 1.0f / 60.0f);

    EXPECT_FLOAT_EQ(out[0].x0, 10.0f);
    EXPECT_FLOAT_EQ(out[0].y1, 40.0f);
}

TEST(Motion, EasesPartOfTheWay)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 0.0f, 0.0f)};
    MotionSmoother s = seeded(start, 0.2f, 1000.0f);

    const std::vector<Line> target{segment(100.0f, 0.0f, 0.0f, 0.0f)};
    const std::vector<Line> &out = s.advance(target, 0.1f);

    // One time constant closes 1 - e^-1 of the gap; half of one closes 1 - e^-0.5.
    const float expected = 100.0f * (1.0f - std::exp(-0.5f));
    EXPECT_NEAR(out[0].x0, expected, 1e-3f);

    // Strictly between the two, which is the whole point.
    EXPECT_GT(out[0].x0, 0.0f);
    EXPECT_LT(out[0].x0, 100.0f);
}

TEST(Motion, ConvergesOnTheTarget)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 0.0f, 0.0f)};
    MotionSmoother s = seeded(start, 0.05f, 1000.0f);

    const std::vector<Line> target{segment(50.0f, -25.0f, 10.0f, 5.0f)};
    for (int i = 0; i < 600; ++i)
        s.advance(target, 1.0f / 60.0f);

    const std::vector<Line> &out = s.advance(target, 1.0f / 60.0f);

    // Motion has to STOP when the fit does. A first-order lag has no overshoot in it,
    // so the displayed positions settle on the fitted ones instead of ringing around
    // them the way a spring with real inertia would.
    EXPECT_NEAR(out[0].x0, 50.0f, 1e-3f);
    EXPECT_NEAR(out[0].y0, -25.0f, 1e-3f);
    EXPECT_NEAR(out[0].x1, 10.0f, 1e-3f);
    EXPECT_NEAR(out[0].y1, 5.0f, 1e-3f);
}

TEST(Motion, FramerateIndependent)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 0.0f, 0.0f)};
    const std::vector<Line> target{segment(100.0f, 0.0f, 0.0f, 0.0f)};

    MotionSmoother coarse = seeded(start, 0.2f, 1000.0f);
    const float once = coarse.advance(target, 1.0f / 30.0f)[0].x0;

    MotionSmoother fine = seeded(start, 0.2f, 1000.0f);
    fine.advance(target, 1.0f / 60.0f);
    const float twice = fine.advance(target, 1.0f / 60.0f)[0].x0;

    // Two half-length steps have to land where one full-length step does, or the cloud
    // would visibly drift faster on a faster machine. Exact for an exponential lag --
    // the residuals multiply to exp(-(dt1 + dt2) / tau) -- so this is float noise only.
    EXPECT_NEAR(once, twice, 1e-3f);
}

TEST(Motion, LongJumpSnapsRatherThanStreaking)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 10.0f, 0.0f)};
    MotionSmoother s = seeded(start, 0.2f, 64.0f);

    // A teleport: well beyond the snap distance, so it must arrive rather than sweep
    // across the picture laying ink the whole way.
    const std::vector<Line> target{segment(500.0f, 400.0f, 510.0f, 400.0f)};
    const std::vector<Line> &out = s.advance(target, 1.0f / 60.0f);

    EXPECT_FLOAT_EQ(out[0].x0, 500.0f);
    EXPECT_FLOAT_EQ(out[0].y0, 400.0f);
    EXPECT_FLOAT_EQ(out[0].x1, 510.0f);
}

TEST(Motion, ShortMoveStillEasesAtTheSameThreshold)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 10.0f, 0.0f)};
    MotionSmoother s = seeded(start, 0.2f, 64.0f);

    // A sigma-scale nudge, the population the threshold has to leave alone.
    const std::vector<Line> target{segment(16.0f, 0.0f, 10.0f, 0.0f)};
    const std::vector<Line> &out = s.advance(target, 1.0f / 60.0f);

    EXPECT_GT(out[0].x0, 0.0f);
    EXPECT_LT(out[0].x0, 16.0f);
}

TEST(Motion, RetireAndReviveSnap)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 10.0f, 0.0f)};
    MotionSmoother s = seeded(start, 0.2f, 1000.0f);

    const std::vector<Line> retired{segment(0.0f, 0.0f, 10.0f, 0.0f, false)};
    EXPECT_FALSE(s.advance(retired, 1.0f / 60.0f)[0].active);

    // Revival puts the segment somewhere new (Optimizer::propose re-rolls both
    // endpoints), and easing it in would draw a stroke sweeping across from wherever
    // it happened to retire. Inside the snap distance, so only the state change can
    // be what forces it.
    const std::vector<Line> revived{segment(30.0f, 30.0f, 40.0f, 30.0f, true)};
    const std::vector<Line> &out = s.advance(revived, 1.0f / 60.0f);

    EXPECT_TRUE(out[0].active);
    EXPECT_FLOAT_EQ(out[0].x0, 30.0f);
    EXPECT_FLOAT_EQ(out[0].y0, 30.0f);
}

TEST(Motion, ReenablingPicksUpFromTheTruth)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 0.0f, 0.0f)};
    MotionSmoother s = seeded(start, 0.2f, 1000.0f);

    // Off for a while, during which the fit moves a long way.
    const std::vector<Line> moved{segment(200.0f, 0.0f, 0.0f, 0.0f)};
    s.setTau(0.0f);
    s.advance(moved, 1.0f / 60.0f);

    // Back on: it must resume from where the segments now are, not ease in from the
    // stale position it was holding when it was switched off.
    s.setTau(0.2f);
    EXPECT_FLOAT_EQ(s.advance(moved, 1.0f / 60.0f)[0].x0, 200.0f);
}

TEST(Motion, ResizeSnaps)
{
    const std::vector<Line> start{segment(0.0f, 0.0f, 0.0f, 0.0f)};
    MotionSmoother s = seeded(start, 0.2f, 1000.0f);

    const std::vector<Line> bigger{segment(100.0f, 0.0f, 0.0f, 0.0f),
                                   segment(200.0f, 0.0f, 0.0f, 0.0f)};
    const std::vector<Line> &out = s.advance(bigger, 1.0f / 60.0f);

    ASSERT_EQ(out.size(), 2u);
    EXPECT_FLOAT_EQ(out[0].x0, 100.0f);
    EXPECT_FLOAT_EQ(out[1].x0, 200.0f);
}

TEST(Motion, EmptySnapshotIsHarmless)
{
    const std::vector<Line> none;

    MotionSmoother s;
    s.setTau(0.2f);
    s.setSnapDistance(64.0f);

    EXPECT_TRUE(s.advance(none, 1.0f / 60.0f).empty());

    // The empty frames before the first publish must not count as a seed, or the first
    // real snapshot would try to ease in from nothing.
    const std::vector<Line> first{segment(10.0f, 20.0f, 30.0f, 40.0f)};
    EXPECT_FLOAT_EQ(s.advance(first, 1.0f / 60.0f)[0].x0, 10.0f);
}
