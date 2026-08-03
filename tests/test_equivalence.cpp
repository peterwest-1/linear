#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "optimizer.h"
#include "raster.h"

// The incremental evaluator's correctness rests entirely on these tests. A broken one
// -- most notably a dirty-pixel union that is not deduplicated -- still produces a
// picture that looks plausible; it just converges to something worse. Comparing
// against the naive evaluator is the only reliable way to catch that.

namespace
{
    // A target with structure at several scales, so mutations land on a mix of flat
    // regions and edges rather than always on uniform background.
    Image mixedTarget(int size = 48)
    {
        Image img;
        img.w = size;
        img.h = size;
        img.px.resize((size_t)size * size);
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
            {
                const float fx = (float)x / (float)size;
                const float fy = (float)y / (float)size;
                float v = 0.5f + 0.4f * std::sin(fx * 9.0f) * std::cos(fy * 7.0f);
                if (x > size / 3 && x < 2 * size / 3 && y > size / 4 && y < size / 2)
                    v = 0.05f; // a hard-edged dark block
                img.px[(size_t)y * size + x] = std::min(1.0f, std::max(0.0f, v));
            }
        return img;
    }

    OptimizerConfig config(uint64_t seed = 12345)
    {
        OptimizerConfig cfg;
        cfg.lines = 60;
        cfg.ink = 0.12f;
        cfg.seed = seed;
        cfg.sigma = 5.0f;
        return cfg;
    }

    bool sameLine(const Line &a, const Line &b)
    {
        return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1 &&
               a.z0 == b.z0 && a.z1 == b.z1;
    }
}

// The primary equivalence test. Each trial, both evaluators judge the same proposal
// from an identical starting state, and the fast one is resynced afterwards so its
// add/subtract rounding drift cannot accumulate and contaminate later trials. That
// isolates the question being asked -- does the incremental delta equal the true
// delta? -- from the unrelated question of how fast float error accretes.
TEST(Equivalence, LockstepAgreesEveryTrial)
{
    const Image target = mixedTarget();
    Optimizer fast(target, config());
    Optimizer ref(target, config());

    ASSERT_DOUBLE_EQ(fast.error(), ref.error()) << "the two runs did not start equal";

    int accepts = 0;
    double worstRelative = 0.0;
    for (int i = 0; i < 3000; ++i)
    {
        const double refBefore = ref.error();
        const bool acceptedRef = ref.stepReference();
        const double refDelta = ref.error() - refBefore;

        const double fastBefore = fast.error();
        const bool acceptedFast = fast.step();
        const double fastDelta = fast.error() - fastBefore;

        ASSERT_EQ(acceptedRef, acceptedFast) << "verdicts differ at trial " << i;

        if (acceptedRef)
        {
            ++accepts;
            // The delta the incremental evaluator reported, versus the change in a
            // full-image recompute. Mathematically the same quantity; numerically they
            // reach it by different routes -- the fast path subtracts the old line and
            // adds the candidate, the reference re-renders every line from scratch --
            // and since ink is float those two routes land a few ulps apart. So the
            // agreement is relative, at around 1e-8 in practice.
            //
            // That is still four orders of magnitude tighter than anything a real bug
            // would produce: a dirty union that double-counted its overlap would get
            // the delta wrong by a fraction of the delta itself, not by an ulp.
            const double scale = std::max(1.0, std::fabs(refDelta));
            ASSERT_NEAR(refDelta, fastDelta, 1e-6 * scale) << "delta differs at trial " << i;
            worstRelative = std::max(worstRelative, std::fabs(refDelta - fastDelta) / scale);
        }

        ASSERT_LE(fast.dirty().size(), fast.ink().size())
            << "dirty list larger than the canvas at trial " << i;

        fast.resync(); // discard drift so the next trial starts from ground truth
    }

    EXPECT_GT(accepts, 100) << "too few accepts for the comparison to mean much";
    std::printf("[          ] worst relative delta disagreement: %.3e over %d accepts\n",
                worstRelative, accepts);
}

// The spec's stage 4 checkpoint, run end to end with no resyncing: identical seeds,
// 10k trials, and the two runs must make the same decisions and finish in the same
// place. Unlike the lockstep test this one lets the fast path's rounding drift
// accumulate, which is the realistic condition.
TEST(Equivalence, TenThousandTrialsEndInTheSameState)
{
    const Image target = mixedTarget();
    Optimizer fast(target, config());
    Optimizer ref(target, config());

    for (int i = 0; i < 10000; ++i)
    {
        const bool acceptedRef = ref.stepReference();
        const bool acceptedFast = fast.step();
        ASSERT_EQ(acceptedRef, acceptedFast) << "verdicts differ at trial " << i;
    }

    ASSERT_EQ(fast.lines().size(), ref.lines().size());
    for (size_t i = 0; i < ref.lines().size(); ++i)
        ASSERT_TRUE(sameLine(fast.lines()[i], ref.lines()[i]))
            << "line " << i << " ended up somewhere different";

    // The reference total is exact; the incremental one has 10k trials of drift on it.
    EXPECT_NEAR(fast.error(), ref.error(), 1e-6 * ref.error());
}

// Duplicate indices in the dirty list are the failure mode the spec warns about:
// pixels in the overlap between the old line and the candidate get counted twice, the
// delta comes out wrong, and mutations that worsen the image start getting accepted.
TEST(Equivalence, DirtyListNeverContainsDuplicates)
{
    Optimizer opt(mixedTarget(), config());

    std::vector<char> seen(opt.ink().size(), 0);
    for (int i = 0; i < 2000; ++i)
    {
        opt.step();

        const std::vector<int> &dirty = opt.dirty();
        for (int index : dirty)
        {
            ASSERT_GE(index, 0);
            ASSERT_LT((size_t)index, seen.size());
            ASSERT_FALSE(seen[(size_t)index]) << "pixel " << index << " listed twice at trial " << i;
            seen[(size_t)index] = 1;
        }
        for (int index : dirty)
            seen[(size_t)index] = 0;
    }
}

// With a tiny sigma the candidate sits almost on top of the line it replaces, so the
// two cover nearly the same pixels. A deduplicated union is then barely larger than
// one line's footprint; concatenating the two sets would be about twice that.
TEST(Equivalence, OverlappingUnionIsSmallerThanTheSumOfItsParts)
{
    OptimizerConfig cfg = config();
    cfg.lines = 1;
    cfg.sigma = 0.05f; // candidate lands essentially on top of the original

    // The point of this test is a line long enough for "half its footprint" to be a
    // meaningful quantity. The shipped placement deliberately makes short strokes --
    // at 0.18 of a 40px target the one line is usually under the 40-pixel bar below
    // and every trial gets skipped -- so this one asks for canvas-wide draws instead.
    cfg.strokeLen = 0.0f;

    Optimizer opt(mixedTarget(), cfg);

    int checked = 0;
    for (int i = 0; i < 200; ++i)
    {
        opt.step();

        // Footprint of the single line as it now stands -- within a hair of both the
        // old line and the candidate, given how small the mutation was.
        size_t marks = 0;
        traverseLine(opt.lines()[0], opt.width(), opt.height(),
                     [&](size_t, float) { ++marks; });
        if (marks < 40)
            continue; // too short to say anything meaningful

        ++checked;
        ASSERT_LT(opt.dirty().size(), (size_t)(1.6 * (double)marks))
            << "dirty union looks like two concatenated sets at trial " << i;
    }
    EXPECT_GT(checked, 20) << "no trial produced a line long enough to test";
}

// Rejected mutations must leave no trace: the candidate is deposited and then removed
// again, and the buffer has to come back. Drift here would compound across the
// overwhelming majority of trials, which are rejections.
TEST(Equivalence, RejectedTrialsRestoreTheInkBuffer)
{
    Optimizer opt(mixedTarget(), config());
    for (int i = 0; i < 500; ++i)
        opt.step();

    std::vector<float> before = opt.ink();
    std::vector<Line> linesBefore = opt.lines();

    int rejects = 0;
    for (int i = 0; i < 2000 && rejects < 200; ++i)
    {
        if (!opt.step())
        {
            ++rejects;
            for (size_t k = 0; k < before.size(); ++k)
                ASSERT_LT(std::fabs(opt.ink()[k] - before[k]), 1e-5f)
                    << "rejected trial altered pixel " << k;
        }
        else
        {
            before = opt.ink();
            linesBefore = opt.lines();
        }
    }
    EXPECT_GT(rejects, 50) << "not enough rejections to test";
}

// The running total is maintained by accumulating deltas, so it drifts away from the
// truth as float rounding accretes. Over a long run that drift has to stay far below
// anything that would affect a decision.
TEST(Equivalence, RunningErrorStaysCloseToTheTruth)
{
    Optimizer opt(mixedTarget(64), config());
    for (int i = 0; i < 200000; ++i)
        opt.step();

    const double truth = opt.computeFullError();
    const double drift = std::fabs(opt.error() - truth);
    EXPECT_LT(drift, 0.001 * truth) << "running " << opt.error() << " vs truth " << truth;

    opt.resync();
    EXPECT_NEAR(opt.error(), opt.computeFullError(), 1e-9);
}

TEST(Equivalence, FastPathErrorNeverIncreases)
{
    Optimizer opt(mixedTarget(), config());

    double previous = opt.error();
    for (int i = 0; i < 5000; ++i)
    {
        opt.step();
        ASSERT_LE(opt.error(), previous) << "error rose at trial " << i;
        previous = opt.error();
    }
    EXPECT_LT(opt.error(), 0.9 * opt.startError());
}
