#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "optimizer.h"
#include "raster.h"

// Where a stroke is PUT, and how dark it is when it gets there.
//
// Neither of these is checkable from the error alone, which is exactly why they need
// their own tests: a run that places its strokes badly, or inks them wrongly, does not
// fail -- it converges to a worse picture and reports a plausible-looking RMSE while
// doing it. That is how the old canvas-wide placement and the old fixed ink survived
// as defaults for as long as they did.

namespace
{
    // Paper with a dark blob well off to one side, so "did the placement go where the
    // ink was owed" is a question with a spatial answer.
    Image blobTarget(int w = 120, int h = 120)
    {
        Image img;
        img.w = w;
        img.h = h;
        img.px.assign((size_t)w * h, 1.0f);

        const float cx = 0.25f * (float)w, cy = 0.5f * (float)h;
        const float r = 0.15f * (float)w;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const float dx = (float)x - cx, dy = (float)y - cy;
                if (dx * dx + dy * dy < r * r)
                    img.px[(size_t)y * w + x] = 0.05f;
            }
        return img;
    }

    Image flatTarget(int w, int h, float value)
    {
        Image img;
        img.w = w;
        img.h = h;
        img.px.assign((size_t)w * h, value);
        return img;
    }

    OptimizerConfig config()
    {
        OptimizerConfig cfg;
        cfg.lines = 200;
        cfg.seed = 7331;
        cfg.ink = 0.1f;   // explicit unless a test is about the derivation
        cfg.sigma = 2.0f; // ditto
        return cfg;
    }

    float lengthOf(const Line &line)
    {
        return std::hypot(line.x1 - line.x0, line.y1 - line.y0);
    }
}

// The bound is on placement, and placement is where the hair came from: endpoints
// drawn independently over the canvas average half the diagonal, and a chord that long
// crosses far more picture than it can ever be right about.
TEST(Placement, SeededStrokesRespectTheLengthBound)
{
    OptimizerConfig cfg = config();
    cfg.strokeLen = 0.2f;

    Optimizer opt(blobTarget(), cfg);

    const float bound = cfg.strokeLen * 120.0f;
    for (const Line &line : opt.lines())
        ASSERT_LE(lengthOf(line), bound + 1e-3f) << "a seeded stroke came out longer than the bound";
}

// The bound is not a cap. A segment that finds a long edge worth spanning has to be
// able to grow onto it one nudge at a time, or the picture could never draw anything
// longer than a fifth of itself.
TEST(Placement, NudgesCanStillGrowASegmentPastTheBound)
{
    OptimizerConfig cfg = config();
    cfg.lines = 40;
    cfg.strokeLen = 0.1f;
    cfg.sigma = 6.0f;

    // A single long horizontal bar: spanning it is the cheapest thing a segment can do.
    Image target = flatTarget(120, 120, 1.0f);
    for (int x = 5; x < 115; ++x)
        for (int y = 58; y < 62; ++y)
            target.px[(size_t)y * 120 + x] = 0.1f;

    Optimizer opt(target, cfg);
    for (int i = 0; i < 200000; ++i)
        opt.step();

    const float bound = cfg.strokeLen * 120.0f;
    float longest = 0.0f;
    for (const Line &line : opt.lines())
        if (line.active)
            longest = std::max(longest, lengthOf(line));

    EXPECT_GT(longest, 2.0f * bound) << "no segment ever grew past its seeded length";
}

// 0 restores the old behaviour exactly, which is what makes it usable as a control in
// a comparison rather than merely as an escape hatch.
TEST(Placement, ZeroLengthBoundDrawsAcrossTheCanvas)
{
    OptimizerConfig cfg = config();
    cfg.strokeLen = 0.0f;

    Optimizer opt(blobTarget(), cfg);

    float longest = 0.0f;
    for (const Line &line : opt.lines())
        longest = std::max(longest, lengthOf(line));
    EXPECT_GT(longest, 100.0f) << "unbounded placement produced nothing canvas-sized";
}

// The point of weighing candidate pixels: strokes should land where ink is owed. On a
// target that is blank apart from one blob, that means on the blob.
TEST(Placement, StrokesLandWhereTheInkIsOwed)
{
    OptimizerConfig hungry = config();
    hungry.strokeLen = 0.15f;
    hungry.hungerSamples = 16;

    OptimizerConfig uniform = hungry;
    uniform.hungerSamples = 1; // a plain uniform draw, for comparison

    // Fraction of segments whose midpoint sits in the left-hand quarter of the canvas,
    // which is where the blob is. Uniform placement would put about a quarter there.
    auto onTheBlob = [](const OptimizerConfig &cfg) {
        Optimizer opt(blobTarget(), cfg);
        int hits = 0;
        for (const Line &line : opt.lines())
            if (0.5f * (line.x0 + line.x1) < 0.4f * 120.0f)
                ++hits;
        return (float)hits / (float)opt.lines().size();
    };

    const float weighted = onTheBlob(hungry);
    const float plain = onTheBlob(uniform);

    EXPECT_GT(weighted, 0.6f) << "weighted placement ignored the only thing on the canvas";
    EXPECT_GT(weighted, plain + 0.2f) << "weighting made no difference to where strokes landed";
}

// Depth is drawn inside the same box every other z lives in. A placement that escaped
// it would park segments where the fit cannot see them -- see the note on zLimit.
TEST(Placement, SeededDepthStaysInsideTheBox)
{
    OptimizerConfig cfg = config();
    cfg.strokeLen = 0.2f;

    Optimizer opt(blobTarget(80, 160), cfg);
    opt.setView(0.7f, 0.3f);

    for (int i = 0; i < 20000; ++i)
        opt.step();

    const float limit = 0.5f * 80.0f;
    for (const Line &line : opt.lines())
    {
        ASSERT_LE(std::fabs(line.z0), limit + 1e-3f);
        ASSERT_LE(std::fabs(line.z1), limit + 1e-3f);
    }
}

// Ink is an exchange rate between a stroke and the darkness it buys, so twice the
// segments must mean half as much darkness each. Getting this backwards -- or fixing
// it at a constant, which is what the old default did -- is what leaves a line drawing
// permanently grey however long it runs.
TEST(Ink, DerivedInkFallsAsSegmentsAreAdded)
{
    OptimizerConfig cfg = config();
    cfg.ink = 0.0f; // derive it
    cfg.lines = 500;
    const float few = Optimizer(blobTarget(), cfg).inkPerStroke();

    cfg.lines = 2000;
    const float many = Optimizer(blobTarget(), cfg).inkPerStroke();

    EXPECT_LT(many, few);
    EXPECT_NEAR(many, few * 0.25f, 0.05f * few) << "the balance is not linear in the line count";
}

TEST(Ink, DarkerTargetsAskForMoreInk)
{
    OptimizerConfig cfg = config();
    cfg.ink = 0.0f;
    cfg.lines = 4000; // enough that neither answer runs into the ceiling

    const float pale = Optimizer(flatTarget(120, 120, 0.8f), cfg).inkPerStroke();
    const float dark = Optimizer(flatTarget(120, 120, 0.3f), cfg).inkPerStroke();

    EXPECT_GT(dark, pale);
}

// An explicit --ink has to survive untouched: the derivation is a default, not a
// correction, and a run that quietly overrode the flag would be impossible to compare
// against anything.
TEST(Ink, AnExplicitValueIsLeftAlone)
{
    OptimizerConfig cfg = config();
    cfg.ink = 0.07f;

    Optimizer opt(blobTarget(), cfg);
    EXPECT_FLOAT_EQ(opt.inkPerStroke(), 0.07f);
    EXPECT_EQ(opt.balancedLineCount(), 0) << "an explicit ink should not report a shortfall";
}

// Past the ceiling the answer is not more ink, it is more segments, and the run should
// say so rather than quietly drawing black slashes. The count it reports has to be the
// one that would actually balance.
TEST(Ink, AnUnreachableTargetReportsTheLineCountItNeeds)
{
    OptimizerConfig cfg = config();
    cfg.ink = 0.0f;
    cfg.lines = 50; // nowhere near enough for a canvas this dark

    Optimizer opt(flatTarget(200, 200, 0.05f), cfg);
    ASSERT_GT(opt.balancedLineCount(), cfg.lines) << "a hopeless target reported no shortfall";

    // Rerun at the count it asked for: the ink should now land under the ceiling.
    OptimizerConfig balanced = cfg;
    balanced.lines = opt.balancedLineCount();
    Optimizer second(flatTarget(200, 200, 0.05f), balanced);
    EXPECT_EQ(second.balancedLineCount(), 0) << "the count it asked for still does not balance";
}

// Sigma is a step in pixels, and a step that means "refine" on a 192px target means
// "throw the endpoint across the room" on a 1600px one. The default has to scale.
TEST(Ink, DerivedSigmaTracksTheImageSize)
{
    OptimizerConfig cfg = config();
    cfg.sigma = 0.0f;

    EXPECT_NEAR(Optimizer(flatTarget(200, 400, 0.5f), cfg).sigma(), 2.0f, 1e-4f);
    EXPECT_NEAR(Optimizer(flatTarget(1200, 1200, 0.5f), cfg).sigma(), 12.0f, 1e-4f);

    cfg.sigma = 5.0f;
    EXPECT_FLOAT_EQ(Optimizer(flatTarget(1200, 1200, 0.5f), cfg).sigma(), 5.0f);
}
