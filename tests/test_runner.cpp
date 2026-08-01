#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <thread>
#include <vector>

#include "runner.h"

// Runner exists to stop the render thread reading a vector the worker is mutating.
// That bug would not crash -- it would show as the odd garbage segment -- so these
// tests check the contract directly rather than waiting to notice it on screen.
// Worth running the suite once under -fsanitize=thread as well; these tests exercise
// the publish path hard enough for TSan to have something to say.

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

    OptimizerConfig smallConfig()
    {
        OptimizerConfig cfg;
        cfg.lines = 60;
        cfg.ink = 0.10f;
        cfg.seed = 12345;
        cfg.sigma = 4.0f;
        return cfg;
    }

    bool allFinite(const std::vector<Line> &lines)
    {
        for (const Line &l : lines)
            if (!std::isfinite(l.x0) || !std::isfinite(l.y0) || !std::isfinite(l.z0) ||
                !std::isfinite(l.x1) || !std::isfinite(l.y1) || !std::isfinite(l.z1))
                return false;
        return true;
    }
}

// A renderer's first frame can happen before the worker has done anything, so the
// initial cloud has to be available immediately rather than after the first publish.
TEST(Runner, PublishesTheInitialCloudBeforeStarting)
{
    Runner runner(discTarget(), smallConfig(), 5000);

    std::vector<Line> lines;
    RunStats stats;
    ASSERT_TRUE(runner.snapshot(lines, stats));
    EXPECT_EQ((int)lines.size(), smallConfig().lines);
    EXPECT_EQ(stats.iters, 0);
    EXPECT_GT(stats.startRmse, 0.0);
    EXPECT_TRUE(allFinite(lines));
}

TEST(Runner, SecondSnapshotWithoutAPublishReportsNothingNew)
{
    Runner runner(discTarget(), smallConfig(), 0);

    std::vector<Line> lines;
    RunStats stats;
    ASSERT_TRUE(runner.snapshot(lines, stats));
    EXPECT_FALSE(runner.snapshot(lines, stats)) << "the renderer would re-upload for nothing";
}

TEST(Runner, RunsToCompletionAndReportsFinished)
{
    Runner runner(discTarget(), smallConfig(), 20000);
    runner.start();

    std::vector<Line> lines;
    RunStats stats;
    for (int i = 0; i < 2000; ++i)
    {
        runner.snapshot(lines, stats);
        if (stats.finished)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    ASSERT_TRUE(stats.finished) << "worker never finished 20000 trials";
    EXPECT_EQ(stats.iters, 20000);
    EXPECT_GT(stats.accepted, 0);
    EXPECT_LT(stats.rmse, stats.startRmse) << "20000 trials made no progress";
}

TEST(Runner, ZeroIterationsFinishesImmediately)
{
    Runner runner(discTarget(), smallConfig(), 0);
    runner.start();

    for (int i = 0; i < 500 && !runner.stats().finished; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));

    const RunStats stats = runner.stats();
    EXPECT_TRUE(stats.finished);
    EXPECT_EQ(stats.iters, 0);
}

// A (1+1) strategy only ever keeps improvements, so every snapshot the renderer sees
// must be at least as good as the one before it. A torn or stale publish would show
// up here as an RMSE that went back up.
TEST(Runner, PublishedErrorNeverIncreases)
{
    Runner runner(discTarget(), smallConfig(), 60000);
    runner.start();

    std::vector<Line> lines;
    RunStats stats;
    double previous = 1e30;
    int seen = 0;

    for (int i = 0; i < 4000; ++i)
    {
        if (runner.snapshot(lines, stats))
        {
            ++seen;
            ASSERT_LE(stats.rmse, previous + 1e-12) << "RMSE rose between snapshots";
            previous = stats.rmse;
            ASSERT_EQ((int)lines.size(), smallConfig().lines);
            ASSERT_TRUE(allFinite(lines)) << "snapshot contained a garbage segment";
        }
        if (stats.finished)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    EXPECT_GT(seen, 1) << "only one snapshot was published across the whole run";
}

// The renderer owns what it is handed. If snapshot() aliased the optimiser's live
// vector, this buffer would keep changing under us while the worker ran.
TEST(Runner, HandedOutSnapshotIsNotAliasedToTheLiveLineSet)
{
    Runner runner(discTarget(), smallConfig(), 200000);
    runner.start();

    std::vector<Line> mine;
    RunStats stats;
    ASSERT_TRUE(runner.snapshot(mine, stats));
    const std::vector<Line> copy = mine;

    // Let the worker churn through a few thousand accepted mutations, taking further
    // snapshots into a DIFFERENT buffer so `mine` is never handed back to the runner.
    std::vector<Line> other;
    for (int i = 0; i < 40; ++i)
    {
        runner.snapshot(other, stats);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_GT(stats.iters, 0) << "the worker never ran, so this proves nothing";

    ASSERT_EQ(mine.size(), copy.size());
    for (size_t i = 0; i < mine.size(); ++i)
    {
        EXPECT_EQ(mine[i].x0, copy[i].x0) << "buffer mutated underneath its owner at " << i;
        EXPECT_EQ(mine[i].y1, copy[i].y1);
    }
}

TEST(Runner, StopMidRunJoinsCleanly)
{
    Runner runner(discTarget(), smallConfig(), 100000000L); // far more than it will finish
    runner.start();

    // Poll rather than sleeping a fixed 20ms. The worker only checks the clock every
    // 256 trials, so under a sanitizer -- where a trial costs an order of magnitude
    // more -- a short fixed sleep can elapse before the first publish and leave
    // stats.iters at zero. That is instrumentation overhead, not a stalled worker.
    for (int i = 0; i < 400 && runner.stats().iters == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    const RunStats stats = runner.stats();
    EXPECT_GT(stats.iters, 0) << "the worker never published any progress";

    runner.requestStop();
    // The destructor joins. If requestStop were not observed this would hang, which
    // ctest surfaces as a timeout rather than a failure -- still a failure.
}

TEST(Runner, DestructingWithoutStartingIsSafe)
{
    Runner runner(discTarget(), smallConfig(), 1000);
    // No start(). Nothing to join, nothing to stop.
    SUCCEED();
}

TEST(Runner, PauseHaltsProgressAndResumeContinuesIt)
{
    Runner runner(discTarget(), smallConfig(), 100000000L);
    runner.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    runner.setPaused(true);
    EXPECT_TRUE(runner.paused());

    // Long enough for at least one paused publish, so `settled` is the worker's real
    // iteration count and not a stale figure from before the pause. Without that this
    // test would pass even if pausing merely stopped publishing.
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    const long settled = runner.stats().iters;

    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    EXPECT_EQ(runner.stats().iters, settled) << "a paused runner kept optimising";

    runner.setPaused(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_GT(runner.stats().iters, settled) << "a resumed runner never restarted";

    runner.requestStop();
}
