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

// ---------------------------------------------------------------------------
// Pacing
//
// The trial rate is a viewing control: flat out, a refit reassembles the picture
// faster than the eye can follow it. Absolute counts are hopeless to assert -- the
// machine, the build and the sanitizer all move them by an order of magnitude -- so
// these compare a paced runner against an unpaced one over the same wall clock.
// ---------------------------------------------------------------------------

namespace
{
    // Trials completed in `ms` milliseconds at the given cap. 0 is unlimited.
    long trialsIn(long speed, int ms)
    {
        Runner runner(discTarget(), smallConfig(), 100000000L);
        runner.setSpeed(speed);
        runner.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        const long iters = runner.stats().iters;
        runner.requestStop();
        return iters;
    }
}

TEST(Runner, UnpacedByDefault)
{
    Runner runner(discTarget(), smallConfig(), 1000);
    EXPECT_EQ(runner.stats().speed, 0) << "a Runner paced itself without being asked to";
}

// Deliberately a ratio, not a count. 200 trials/s is far enough below what any build
// manages unpaced -- including a ThreadSanitizer one -- that the gap survives a very
// slow machine.
TEST(Runner, SpeedCapHoldsTheTrialRateDown)
{
    const long unpaced = trialsIn(0, 400);
    const long paced = trialsIn(200, 400);

    // Skipped rather than failed when the reference run is too slow to compare
    // against -- on a loaded machine, or under a sanitizer, the gap can close for
    // reasons that have nothing to do with pacing. An inconclusive test should say so.
    if (unpaced < 2000)
        GTEST_SKIP() << "the unpaced run managed only " << unpaced
                     << " trials in 400ms; too loaded to compare against";

    EXPECT_GT(paced, 0) << "a paced runner stopped entirely";
    EXPECT_LT(paced, unpaced / 10) << "the cap did not hold the rate down";
}

// The failure this guards against is specific and invisible in the numbers: publishes
// used to be gated behind a 256-trial stride, which at a few hundred trials a second
// is most of a second between frames. The window would look hung rather than slow --
// which is the opposite of the point of pacing it.
TEST(Runner, APacedRunnerStillPublishesOften)
{
    Runner runner(discTarget(), smallConfig(), 100000000L);
    runner.setSpeed(300);
    runner.start();

    std::vector<Line> lines;
    RunStats stats;
    int published = 0;
    for (int i = 0; i < 400; ++i)
    {
        if (runner.snapshot(lines, stats))
            ++published;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // 400ms at the 8ms publish interval is up to 50; anything in double figures means
    // the renderer is being fed rather than starved.
    EXPECT_GT(published, 10) << "only " << published << " snapshots in 400ms of paced running";
    runner.requestStop();
}

TEST(Runner, SpeedCanBeChangedMidRun)
{
    Runner runner(discTarget(), smallConfig(), 100000000L);
    runner.setSpeed(500);
    runner.start();

    for (int i = 0; i < 400 && runner.stats().speed != 500; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ASSERT_EQ(runner.stats().speed, 500) << "the initial cap never reached the worker";

    runner.setSpeed(0);
    RunStats stats;
    for (int i = 0; i < 400; ++i)
    {
        stats = runner.stats();
        if (stats.speed == 0)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_EQ(stats.speed, 0) << "the cap was never lifted";

    // And lifting it actually lets the run go: a hundred trials at the old cap would
    // have taken 200ms.
    const long before = runner.stats().iters;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_GT(runner.stats().iters - before, 200) << "the run stayed paced after the lift";

    runner.requestStop();
}

// A pause banks no trials. Without the reset, pausing for ten seconds at 500 trials/s
// would owe 5000 of them on resume and fire the lot off instantly -- exactly the jump
// pacing exists to remove.
TEST(Runner, PausingDoesNotBankTrials)
{
    Runner runner(discTarget(), smallConfig(), 100000000L);
    runner.setSpeed(400);
    runner.start();

    runner.setPaused(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const long settled = runner.stats().iters;
    runner.setPaused(false);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // 100ms at 400/s is 40 trials, plus the burst cap of 100ms worth. Generous, but
    // an unbanked resume would show up here as hundreds.
    EXPECT_LT(runner.stats().iters - settled, 250L) << "the pause was paid back as a burst";
    runner.requestStop();
}

// The viewer draws at the ink the STATS report, not the ink the config asked for, and
// with a derived default the config's value is 0. Publishing a 0 here would put the
// renderer's alpha at 1 - exp(0) = 0 and the window would show a blank sheet of paper
// while the fit ran perfectly well behind it.
TEST(Runner, DerivedInkReachesTheStats)
{
    OptimizerConfig cfg = smallConfig();
    cfg.ink = 0.0f; // derive it, as the shipped default does

    Runner runner(discTarget(), cfg, 5000);
    runner.start();

    std::vector<Line> lines;
    RunStats stats;
    for (int i = 0; i < 200 && stats.iters == 0; ++i)
    {
        runner.snapshot(lines, stats);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    ASSERT_GT(stats.iters, 0) << "the worker never published anything";
    EXPECT_GT(stats.ink, 0.0f) << "the derived ink never reached the renderer";
}

// ---------------------------------------------------------------------------
// Reset
//
// Posted like the other live controls, so the interesting part is not that the
// Optimizer restarts -- test_optimizer covers that -- but that the Runner's own
// bookkeeping restarts with it: the counters, the trial budget, and the published
// stats a panel is reading.
// ---------------------------------------------------------------------------

namespace
{
    // Polls until the predicate holds or the patience runs out. Every one of these
    // has to cross to the worker thread and back, and a loaded CI box is slow.
    template <typename Fn>
    RunStats waitForStats(Runner &runner, Fn ready, int attempts = 1000)
    {
        RunStats stats = runner.stats();
        for (int i = 0; i < attempts && !ready(stats); ++i)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            stats = runner.stats();
        }
        return stats;
    }
}

TEST(Runner, ResetTakesTheRunBackToTheStart)
{
    Runner runner(discTarget(), smallConfig(), 100000000L);
    runner.start();

    const RunStats working =
        waitForStats(runner, [](const RunStats &s) { return s.iters > 2000; });
    ASSERT_GT(working.iters, 2000) << "the worker never got going";
    ASSERT_LT(working.rmse, working.startRmse) << "nothing was achieved to throw away";

    // Paused first, so the restarted run cannot immediately optimise the evidence
    // away before the assertions below get to look at it.
    runner.setPaused(true);
    runner.reset();

    const RunStats after = waitForStats(runner, [](const RunStats &s) { return s.iters == 0; });
    EXPECT_EQ(after.iters, 0);
    EXPECT_EQ(after.accepted, 0);
    EXPECT_GT(after.rmse, working.rmse) << "reset kept the fitted picture";
    EXPECT_DOUBLE_EQ(after.rmse, after.startRmse) << "the baseline was not rebaselined";
    EXPECT_FALSE(after.finished);

    runner.requestStop();
}

// A reset is most useful on a run that has already ended -- watching it converge is
// what prompts wanting to see it again -- so it has to hand the trials back as well
// as the picture.
TEST(Runner, ResetRefillsTheBudgetOfAFinishedRun)
{
    Runner runner(discTarget(), smallConfig(), 20000);
    runner.start();

    const RunStats done = waitForStats(runner, [](const RunStats &s) { return s.finished; });
    ASSERT_TRUE(done.finished) << "worker never finished 20000 trials";

    runner.reset();

    const RunStats again =
        waitForStats(runner, [](const RunStats &s) { return s.finished && s.iters == 20000; });
    EXPECT_TRUE(again.finished);
    EXPECT_EQ(again.iters, 20000) << "the restarted run did not get its trials back";
    EXPECT_LT(again.rmse, again.startRmse) << "the second pass made no progress";

    runner.requestStop();
}

// The settings ride through: a reset restarts the drawing, not the session.
TEST(Runner, ResetKeepsTheLiveSettings)
{
    Runner runner(discTarget(), smallConfig(), 100000000L);
    runner.setSpeed(4000);
    runner.setInk(0.25f);
    runner.start();

    const RunStats before =
        waitForStats(runner, [](const RunStats &s) { return s.ink == 0.25f && s.iters > 0; });
    ASSERT_FLOAT_EQ(before.ink, 0.25f) << "the ink change never reached the worker";

    runner.setPaused(true);
    runner.reset();

    const RunStats after = waitForStats(runner, [](const RunStats &s) { return s.iters == 0; });
    EXPECT_FLOAT_EQ(after.ink, 0.25f);
    EXPECT_FLOAT_EQ(after.sigma, before.sigma);
    EXPECT_EQ(after.speed, 4000);

    runner.requestStop();
}
