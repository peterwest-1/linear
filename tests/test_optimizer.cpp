#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "optimizer.h"

namespace
{
    // A small synthetic target: a dark disc on a light field. Small keeps the naive
    // evaluator fast enough to run inside a unit test.
    Image discTarget(int size = 32)
    {
        Image img;
        img.w = size;
        img.h = size;
        img.px.resize((size_t)size * size);
        const float c = 0.5f * (float)(size - 1);
        const float r = 0.30f * (float)size;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
            {
                const float dx = (float)x - c, dy = (float)y - c;
                img.px[(size_t)y * size + x] = (dx * dx + dy * dy < r * r) ? 0.1f : 0.9f;
            }
        return img;
    }

    OptimizerConfig smallConfig()
    {
        OptimizerConfig cfg;
        cfg.lines = 40;
        cfg.ink = 0.10f;
        cfg.seed = 12345;
        cfg.sigma = 4.0f;
        return cfg;
    }
}

TEST(Optimizer, StartsWithNonZeroErrorAndRendersSomething)
{
    const Image target = discTarget();
    Optimizer opt(target, smallConfig());

    EXPECT_GT(opt.error(), 0.0);
    EXPECT_EQ(opt.error(), opt.startError());
    EXPECT_EQ((int)opt.lines().size(), smallConfig().lines);

    const Image rendered = opt.render();
    EXPECT_EQ(rendered.w, target.w);
    EXPECT_EQ(rendered.h, target.h);

    bool anyInk = false;
    for (float v : opt.ink())
        anyInk = anyInk || v > 0.0f;
    EXPECT_TRUE(anyInk) << "initial random cloud deposited no ink at all";
}

// A (1+1) strategy only ever keeps improvements, so the running error must be
// non-increasing over the whole run -- not merely lower at the end.
TEST(Optimizer, ErrorNeverIncreases)
{
    Optimizer opt(discTarget(), smallConfig());

    double previous = opt.error();
    for (int i = 0; i < 600; ++i)
    {
        opt.stepReference();
        ASSERT_LE(opt.error(), previous) << "error rose at trial " << i;
        previous = opt.error();
    }
    EXPECT_LT(opt.error(), opt.startError()) << "600 trials made no progress at all";
}

// The reference evaluator re-renders from scratch every trial, so its running total
// should be exactly the full recompute -- no drift to tolerate.
TEST(Optimizer, ReferenceRunningErrorMatchesFullRecompute)
{
    Optimizer opt(discTarget(), smallConfig());
    for (int i = 0; i < 300; ++i)
        opt.stepReference();

    EXPECT_NEAR(opt.error(), opt.computeFullError(), 1e-9);
}

TEST(Optimizer, SameSeedGivesIdenticalRun)
{
    const Image target = discTarget();
    Optimizer a(target, smallConfig());
    Optimizer b(target, smallConfig());

    for (int i = 0; i < 200; ++i)
    {
        const bool accA = a.stepReference();
        const bool accB = b.stepReference();
        ASSERT_EQ(accA, accB) << "diverged at trial " << i;
    }

    ASSERT_EQ(a.lines().size(), b.lines().size());
    for (size_t i = 0; i < a.lines().size(); ++i)
    {
        EXPECT_EQ(a.lines()[i].x0, b.lines()[i].x0);
        EXPECT_EQ(a.lines()[i].y1, b.lines()[i].y1);
    }
    EXPECT_EQ(a.error(), b.error());
}

TEST(Optimizer, DifferentSeedGivesDifferentRun)
{
    const Image target = discTarget();
    OptimizerConfig other = smallConfig();
    other.seed = 999;

    Optimizer a(target, smallConfig());
    Optimizer b(target, other);
    EXPECT_NE(a.error(), b.error());
}

// Under the front view z carries no fitness signal, so it must survive every mutation
// untouched -- both because re-rolling it would waste RNG draws and because the viewer
// would flicker. Once the fit is re-aimed off the front that stops being true and z
// becomes a coordinate like any other; tests/test_refit.cpp covers the other side.
TEST(Optimizer, MutationPreservesZUnderTheFrontView)
{
    Optimizer opt(discTarget(), smallConfig());

    for (int i = 0; i < 500; ++i)
    {
        const Mutation m = opt.propose();
        const Line &original = opt.lines()[(size_t)m.index];
        ASSERT_EQ(m.candidate.z0, original.z0) << "z0 changed at trial " << i;
        ASSERT_EQ(m.candidate.z1, original.z1) << "z1 changed at trial " << i;
    }
}

// Checks the weighted roll actually splits three ways in roughly the intended
// proportions. A miswired operator selection would still produce a plausible image,
// just a worse one, so it is worth pinning down.
TEST(Optimizer, MutationMixHitsAllThreeOperators)
{
    Optimizer opt(discTarget(), smallConfig());

    int teleport = 0, oneEnd = 0, both = 0;
    const int trials = 4000;
    for (int i = 0; i < trials; ++i)
    {
        const Mutation m = opt.propose();
        const Line &o = opt.lines()[(size_t)m.index];
        const bool movedA = m.candidate.x0 != o.x0 || m.candidate.y0 != o.y0;
        const bool movedB = m.candidate.x1 != o.x1 || m.candidate.y1 != o.y1;

        if (!movedA && !movedB)
            continue; // a gaussian draw that rounded to no change

        if (movedA && movedB)
        {
            // Translate moves both endpoints by the same offset; teleport does not.
            const float ddx = (m.candidate.x0 - o.x0) - (m.candidate.x1 - o.x1);
            const float ddy = (m.candidate.y0 - o.y0) - (m.candidate.y1 - o.y1);
            if (std::fabs(ddx) < 1e-4f && std::fabs(ddy) < 1e-4f)
                ++both;
            else
                ++teleport;
        }
        else
            ++oneEnd;
    }

    // Generous bounds -- this is checking the operators are wired up, not the exact
    // constants. Expected mix is roughly 6 / 49 / 45.
    EXPECT_GT(teleport, trials / 50);
    EXPECT_LT(teleport, trials / 8);
    EXPECT_GT(oneEnd, trials / 4);
    EXPECT_GT(both, trials / 4);
}

// ---------------------------------------------------------------------------
// Reset
//
// The viewer's R key and its "reset" button both land here. What makes it worth
// testing rather than eyeballing is the claim it makes: not merely "scatter a fresh
// cloud" but "put the run back where it began", which means the same population, the
// same error baseline and the same sequence of trials afterwards.
// ---------------------------------------------------------------------------

namespace
{
    bool sameLine(const Line &a, const Line &b)
    {
        return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1 &&
               a.z0 == b.z0 && a.z1 == b.z1 && a.active == b.active;
    }

    bool samePopulation(const std::vector<Line> &a, const std::vector<Line> &b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (!sameLine(a[i], b[i]))
                return false;
        return true;
    }
}

TEST(Optimizer, ResetRestoresTheOpeningCloud)
{
    Optimizer opt(discTarget(), smallConfig());
    const std::vector<Line> opening = opt.lines();
    const double openingError = opt.error();

    for (int i = 0; i < 3000; ++i)
        opt.step();
    ASSERT_LT(opt.error(), openingError) << "3000 trials made no progress to undo";

    opt.reset();

    EXPECT_TRUE(samePopulation(opt.lines(), opening))
        << "reset scattered a different cloud than the one the run opened on";
    EXPECT_DOUBLE_EQ(opt.error(), openingError);

    // Rebaselined too. "% of start" is read straight off this, and leaving it at the
    // old baseline would have the restarted run reporting progress it has not made.
    EXPECT_EQ(opt.error(), opt.startError());
}

// Rewinding the RNG is the difference between a reset and just another random draw:
// with nothing else touched, the trials after one retrace the trials before it.
TEST(Optimizer, ResetReplaysTheSameRun)
{
    Optimizer opt(discTarget(), smallConfig());
    for (int i = 0; i < 2000; ++i)
        opt.step();
    const double firstPass = opt.error();
    const std::vector<Line> firstLines = opt.lines();

    opt.reset();
    for (int i = 0; i < 2000; ++i)
        opt.step();

    EXPECT_DOUBLE_EQ(opt.error(), firstPass);
    EXPECT_TRUE(samePopulation(opt.lines(), firstLines)) << "the replay diverged";
}

// The settings are not part of the drawing. Resetting after moving a slider has to
// scatter under the NEW value, or the one thing the button is for -- watching the same
// run again at a different ink -- would not work.
TEST(Optimizer, ResetKeepsTheLiveSettings)
{
    Optimizer opt(discTarget(), smallConfig());
    opt.setInk(0.35f);
    opt.setSigma(1.25f);
    for (int i = 0; i < 500; ++i)
        opt.step();

    opt.reset();

    EXPECT_FLOAT_EQ(opt.inkPerStroke(), 0.35f);
    EXPECT_FLOAT_EQ(opt.sigma(), 1.25f);

    // And the cloud was laid down at that ink rather than the one the run started
    // with: the running error still agrees with a recompute over the whole buffer,
    // which it would not if the deposits and the weight had come apart.
    EXPECT_GT(opt.error(), 0.0);
    EXPECT_NEAR(opt.error(), opt.computeFullError(), 1e-9);
}
