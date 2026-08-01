#include <gtest/gtest.h>

#include <cmath>
#include <vector>

#include "optimizer.h"
#include "raster.h"

// Retirement, and the white point that makes it useful.
//
// The two are a pair. Retirement alone is nearly inert on a photograph, because a
// segment is only allowed to step out when its ink is not lowering the error -- and
// on a target whose background is 0.965 rather than 1.0, the strokes strewn across
// that background are lowering it. They are the background. Raising the white point
// is what turns them into surplus, and only then does retirement clear them.

namespace
{
    // Uniform paper. Nothing on it wants ink, so every segment is surplus from the
    // first trial -- the cleanest possible statement of "these are not earning their
    // keep".
    Image blankTarget(int size, float value)
    {
        Image img;
        img.w = size;
        img.h = size;
        img.px.assign((size_t)size * size, value);
        return img;
    }

    // Paper with a dark blob in the middle, which is roughly the situation the flag
    // exists for: a subject worth drawing surrounded by near-white that is not white.
    Image blobTarget(int size, float background)
    {
        Image img;
        img.w = size;
        img.h = size;
        img.px.assign((size_t)size * size, background);
        const float c = 0.5f * (float)(size - 1);
        const float r = 0.22f * (float)size;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
            {
                const float dx = (float)x - c, dy = (float)y - c;
                if (dx * dx + dy * dy < r * r)
                    img.px[(size_t)y * size + x] = 0.15f;
            }
        return img;
    }

    OptimizerConfig config()
    {
        OptimizerConfig cfg;
        cfg.lines = 80;
        cfg.ink = 0.10f;
        cfg.seed = 4242;
        cfg.sigma = 6.0f;
        cfg.white = 1.0f; // off unless a test asks for it
        return cfg;
    }

    int run(Optimizer &opt, int trials)
    {
        int accepted = 0;
        for (int i = 0; i < trials; ++i)
            accepted += opt.step() ? 1 : 0;
        return accepted;
    }
}

TEST(Cull, EverySegmentStartsInThePicture)
{
    Optimizer opt(blobTarget(48, 0.9f), config());
    EXPECT_EQ(opt.activeLines(), config().lines);
}

// The headline case. On pure paper there is nowhere useful for a stroke to go, so
// the only move that helps is leaving -- and it must actually be taken.
TEST(Cull, SegmentsWithNothingToDrawRetire)
{
    Optimizer opt(blankTarget(48, 1.0f), config());
    const double start = opt.error();

    run(opt, 40000);

    EXPECT_LT(opt.activeLines(), config().lines / 2)
        << "segments stayed in a picture that wanted no ink at all";
    EXPECT_LT(opt.error(), start);
}

// Retirement is a proposal like any other, judged by the same rule. It must not fire
// where the ink is wanted, or the picture would thin out as it converged.
TEST(Cull, SegmentsThatAreEarningTheirInkStay)
{
    // Solid black: every stroke anywhere is an improvement, and none should leave.
    Optimizer opt(blankTarget(48, 0.0f), config());
    run(opt, 20000);
    EXPECT_EQ(opt.activeLines(), config().lines) << "a useful segment was retired";
}

// A retired segment must be genuinely absent -- not merely flagged. If it still
// deposited ink the picture would be unchanged and the whole feature cosmetic.
TEST(Cull, RetiredSegmentsDepositNothing)
{
    const Image target = blankTarget(32, 1.0f);
    Optimizer opt(target, config());
    run(opt, 20000);
    ASSERT_LT(opt.activeLines(), config().lines) << "nothing retired, so this proves nothing";

    std::vector<float> expected((size_t)target.w * target.h, 0.0f);
    for (const Line &line : opt.lines())
        if (line.active)
            depositLine(expected, target.w, target.h, line, 0.10f);

    const std::vector<float> &actual = opt.ink();
    ASSERT_EQ(expected.size(), actual.size());
    for (size_t i = 0; i < expected.size(); ++i)
        ASSERT_NEAR(expected[i], actual[i], 1e-4f) << "ink differs at pixel " << i;
}

// Retirement is a parking space, not a grave. A retired segment has to be able to
// come back, or a run that clears the background early has permanently thrown away
// the segments it needs when the subject is refined later.
TEST(Cull, RetiredSegmentsCanBeRecalled)
{
    Optimizer opt(blankTarget(40, 1.0f), config());
    run(opt, 30000);
    ASSERT_LT(opt.activeLines(), config().lines / 2) << "nothing retired, so this proves nothing";

    // Every proposal drawn for a retired segment must be an offer to bring it back
    // somewhere new. Nudging one would be a trial spent comparing nothing to nothing.
    int offers = 0, other = 0;
    for (int i = 0; i < 20000; ++i)
    {
        const Mutation m = opt.propose();
        if (opt.lines()[(size_t)m.index].active)
            continue;
        ++offers;
        if (!m.candidate.active)
            ++other;
    }
    EXPECT_GT(offers, 0) << "no proposal ever picked a retired segment";
    EXPECT_EQ(other, 0) << "a retired segment was offered something other than a way back";
}

// The white point is a property of the target, applied once. Everything downstream --
// the reported RMSE, the baseline it is a percentage of -- is measured against the
// thing actually being fitted.
TEST(Cull, WhitePointLiftsNearWhiteToPaper)
{
    OptimizerConfig cfg = config();
    cfg.lines = 1;
    cfg.white = 0.95f;

    // 0.965 is assets/t3_sphere.png's background, the case this exists for.
    Optimizer clipped(blankTarget(16, 0.965f), cfg);

    cfg.white = 1.0f;
    Optimizer asGiven(blankTarget(16, 0.965f), cfg);

    // Fitted as paper, an empty canvas is already perfect; fitted as given it is not.
    EXPECT_LT(clipped.startError(), asGiven.startError());
    EXPECT_GT(asGiven.startError(), 0.0);
}

TEST(Cull, WhitePointLeavesRealToneAlone)
{
    OptimizerConfig cfg = config();
    cfg.lines = 1;
    cfg.white = 0.95f;

    // Below the threshold, so it is tone rather than paper and must survive intact.
    Optimizer a(blankTarget(16, 0.90f), cfg);
    cfg.white = 1.0f;
    Optimizer b(blankTarget(16, 0.90f), cfg);
    EXPECT_DOUBLE_EQ(a.startError(), b.startError());
}

// The pair working together, on the shape of target that motivated them: a subject on
// a background that is nearly but not quite white.
//
// Measured on ink in the background rather than on the retirement count, because
// retirement turns out to be the smaller half of the effect. Given somewhere better
// to be, a surplus stroke RELOCATES -- it only steps out when the picture has no use
// for it anywhere. Both routes empty the background; only one of them shows up as a
// change in the segment count, and on the real assets it is the quieter one.
TEST(Cull, WhitePointIsWhatLetsTheBackgroundClear)
{
    constexpr int kSize = 48;

    auto backgroundInk = [](const Optimizer &opt) {
        double sum = 0.0;
        int count = 0;
        const float c = 0.5f * (float)(kSize - 1);
        const float r = 0.32f * (float)kSize; // outside the blob, with a margin
        for (int y = 0; y < kSize; ++y)
            for (int x = 0; x < kSize; ++x)
            {
                const float dx = (float)x - c, dy = (float)y - c;
                if (dx * dx + dy * dy > r * r)
                {
                    sum += opt.ink()[(size_t)y * kSize + x];
                    ++count;
                }
            }
        return count > 0 ? sum / count : 0.0;
    };

    OptimizerConfig cfg = config();
    cfg.lines = 120;

    cfg.white = 1.0f;
    Optimizer asGiven(blobTarget(kSize, 0.965f), cfg);
    run(asGiven, 60000);

    cfg.white = 0.95f;
    Optimizer clipped(blobTarget(kSize, 0.965f), cfg);
    run(clipped, 60000);

    // Measured at 0.0217 against 0.0030 -- a seven-fold difference. Fitted as given,
    // a background of 0.965 asks for an optical density of -ln(0.965) = 0.036 and the
    // strokes laying it down are all lowering the error. Fitted as paper it asks for
    // nothing, and they leave.
    EXPECT_LT(backgroundInk(clipped), 0.4 * backgroundInk(asGiven))
        << "raising the white point did not clear the background";
}
