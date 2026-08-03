#include <gtest/gtest.h>

#include <cmath>

#include "optimizer.h"

// Rechenberg's 1/5th success rule. The rule itself is three lines of arithmetic; what
// these tests are really protecting is the pair of clamps, and the fact that BOTH
// evaluators adapt. A miswired version still produces a picture -- just a worse one,
// or one that stops improving partway through and gives no indication why.

namespace
{
    Image discTarget(int size = 48)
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

    OptimizerConfig config()
    {
        OptimizerConfig cfg;
        cfg.lines = 40;
        cfg.ink = 0.10f;
        cfg.seed = 12345;
        cfg.sigma = 8.0f;
        cfg.adaptSigma = true; // off in the shipped default; these tests are about it

        // The shipped white point would lift every near-white pixel of the target to
        // paper, and selfMatchedTarget() below needs the target reproduced EXACTLY --
        // its whole premise is a run that starts at zero error. Fitting as given is
        // what makes that true.
        cfg.white = 1.0f;

        // Same premise, second requirement. Placement normally reads the residual to
        // decide where a stroke goes, which makes the initial cloud a function of the
        // target -- and selfMatchedTarget builds its target FROM a cloud, so the two
        // would chase each other and the run would not start at zero. At 1 the
        // tournament is a plain uniform draw and the cloud depends on the seed alone.
        cfg.hungerSamples = 1;
        return cfg;
    }

    // A target that the initial cloud already reproduces exactly.
    //
    // Getting a genuinely low accept rate is harder than it looks. The obvious choice
    // -- a blank white target -- does the opposite: the random cloud starts far too
    // dark, so flinging lines off-canvas removes ink and gets ACCEPTED, and the rate
    // runs high. Seeding a throwaway optimiser and using its own render as the target
    // starts the real one at zero error, where every mutation can only make things
    // worse.
    Image selfMatchedTarget(const OptimizerConfig &cfg, int size = 48)
    {
        Image blank;
        blank.w = size;
        blank.h = size;
        blank.px.assign((size_t)size * size, 1.0f);

        Optimizer probe(blank, cfg); // same seed -> same initial cloud
        return probe.render();
    }
}

TEST(Adaptive, DisabledLeavesSigmaExactlyWhereItStarted)
{
    OptimizerConfig cfg = config();
    cfg.adaptSigma = false;

    Optimizer opt(discTarget(), cfg);
    for (int i = 0; i < 20000; ++i)
        opt.step();

    EXPECT_EQ(opt.sigma(), cfg.sigma);
}

TEST(Adaptive, SigmaIsUntouchedUntilTheWindowCloses)
{
    Optimizer opt(discTarget(), config());
    for (int i = 0; i < 1999; ++i)
        opt.step();

    EXPECT_EQ(opt.sigma(), config().sigma) << "sigma moved mid-window";
}

// Starting from a perfect match, essentially nothing can be accepted, so the rule
// should keep shrinking the step.
TEST(Adaptive, SigmaShrinksWhenNothingIsAccepted)
{
    const OptimizerConfig cfg = config();
    Optimizer opt(selfMatchedTarget(cfg), cfg);
    ASSERT_NEAR(opt.error(), 0.0, 1e-6) << "the target was not self-matched after all";

    const float start = opt.sigma();
    for (int i = 0; i < 40000; ++i)
        opt.step();

    EXPECT_LT(opt.sigma(), start) << "sigma did not shrink on a run that accepts nothing";
}

// The clamp the spec calls out as required. Without it sigma decays geometrically --
// 0.90 per window -- until every proposal is a sub-pixel nudge and the optimiser is
// stuck with no route back to a useful step size.
TEST(Adaptive, SigmaNeverCollapsesToZero)
{
    const OptimizerConfig cfg = config();
    Optimizer opt(selfMatchedTarget(cfg), cfg);

    // Far more windows than it takes to decay from 8.0 to nothing: 0.9^n * 8 reaches
    // 1e-3 by n = 86, and this runs 150 windows.
    for (int i = 0; i < 150 * 2000; ++i)
        opt.step();

    EXPECT_GE(opt.sigma(), 0.3f) << "sigma fell through the lower clamp and the run is stalled";
    EXPECT_GT(opt.sigma(), 0.0f);
}

// What the lower clamp is actually worth. It does NOT reliably let sigma climb back
// out -- measured, the rule tends to sit on whichever clamp it reached. What it does
// guarantee is that the step never decays to nothing, so a run parked on the floor is
// still doing real work rather than proposing sub-pixel nudges forever.
TEST(Adaptive, RunsParkedOnTheFloorStillMakeProgress)
{
    OptimizerConfig cfg = config();
    cfg.sigma = 0.3f; // start pinned at the floor

    Optimizer opt(discTarget(), cfg);
    const double start = opt.error();

    for (int i = 0; i < 20000; ++i)
        opt.step();

    EXPECT_GE(opt.sigma(), 0.3f);
    EXPECT_LT(opt.error(), 0.9 * start) << "a run at the floor made no meaningful progress";
}

TEST(Adaptive, SigmaIsCappedAtHalfTheLongerSide)
{
    OptimizerConfig cfg = config();
    cfg.lines = 4;
    cfg.sigma = 1000.0f; // absurd starting point, far above the cap

    const Image target = discTarget(48);
    Optimizer opt(target, cfg);

    // The initial value is taken as given -- only the ADAPTED value is clamped, so
    // that a test asking for a deliberately tiny or huge sigma still gets it.
    EXPECT_EQ(opt.sigma(), 1000.0f);

    for (int i = 0; i < 20000; ++i)
        opt.step();

    EXPECT_LE(opt.sigma(), 0.5f * 48.0f) << "sigma stayed above the upper clamp";
}

// If only one evaluator adapted, the two would propose differently from the first
// window onward and every equivalence test would quietly stop comparing like with
// like -- while still passing, because both would still be self-consistent.
TEST(Adaptive, BothEvaluatorsAdaptIdentically)
{
    const Image target = discTarget();
    Optimizer fast(target, config());
    Optimizer ref(target, config());

    for (int i = 0; i < 6000; ++i)
    {
        const bool a = fast.step();
        const bool b = ref.stepReference();
        ASSERT_EQ(a, b) << "verdicts diverged at trial " << i;
        ASSERT_EQ(fast.sigma(), ref.sigma()) << "sigma diverged at trial " << i;
    }

    EXPECT_NE(fast.sigma(), config().sigma) << "neither evaluator adapted at all";
}

// CHARACTERISATION TEST -- it pins measured behaviour, not desired behaviour.
//
// The rule does not settle at an intermediate step size on this problem; it walks to
// one of its clamps and stays. That is the reason adaptSigma defaults to off, and
// this is the guard on that reasoning: if someone later replaces the accept-rate
// signal with something that genuinely equilibrates, THIS TEST SHOULD FAIL and should
// be rewritten to assert the better behaviour.
TEST(Adaptive, RuleWalksToAClampRatherThanSettling)
{
    OptimizerConfig cfg = config();
    cfg.lines = 200;

    const Image target = discTarget(64);
    Optimizer opt(target, cfg);

    for (int i = 0; i < 100000; ++i)
        opt.step();

    const float floorValue = 0.3f;
    const float capValue = 0.5f * 64.0f;
    const bool atAClamp = opt.sigma() <= floorValue * 1.001f || opt.sigma() >= capValue * 0.999f;

    EXPECT_TRUE(atAClamp) << "sigma settled at " << opt.sigma()
                          << ", between the clamps -- if the rule now equilibrates, "
                             "rewrite this test and revisit the adaptSigma default";
}

// There is deliberately NO unit test asserting that adaptation converges worse.
//
// It does at the size this project actually runs -- 256x256, 4000 lines, 1M trials --
// but not on a 64px disc with 200 lines, where the two are comparable. The penalty
// comes from thousands of redundant segments being flung off a small canvas, so it
// needs the real regime to show up, and that regime takes about ten seconds a run.
// Asserting it from a toy case would be asserting something untrue in general; the
// measurements live in the comments in optimizer.cpp and in the commit message
// instead, where they can be stated with their conditions attached.

TEST(Adaptive, SigmaStaysFinite)
{
    Optimizer opt(discTarget(), config());
    for (int i = 0; i < 50000; ++i)
    {
        opt.step();
        ASSERT_TRUE(std::isfinite(opt.sigma())) << "sigma went non-finite at trial " << i;
    }
}
