#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <thread>

#include "optimizer.h"
#include "runner.h"

// Re-aiming the fit at an orbit angle.
//
// The claim being tested is specific: after setView(a), running trials makes the
// picture resolve when the cloud is seen from a -- and, as the flip side of the same
// coin, stop resolving from the front. A refit that quietly kept fitting the front
// would look identical in the window, since the front is where you were before you
// dragged.

namespace
{
    Image discTarget(int size = 40)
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
        cfg.lines = 60;
        cfg.ink = 0.12f;
        cfg.seed = 777;
        cfg.sigma = 5.0f;
        return cfg;
    }

    void run(Optimizer &opt, int trials)
    {
        for (int i = 0; i < trials; ++i)
            opt.step();
    }

    // Deliberately NOT square. On a square target half the shorter side and half the
    // longer side are the same number, so the depth box's bound cannot be got wrong in
    // a way any test would notice -- which is exactly how the off-canvas curtains got
    // in. Twice as tall as it is wide makes the two bounds differ by a factor of two.
    Image tallTarget(int w = 48, int h = 96)
    {
        Image img;
        img.w = w;
        img.h = h;
        img.px.resize((size_t)w * h);
        const float cx = 0.5f * (float)(w - 1), cy = 0.5f * (float)(h - 1);
        const float r = 0.30f * (float)w;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const float dx = (float)x - cx, dy = (float)y - cy;
                img.px[(size_t)y * w + x] = (dx * dx + dy * dy < r * r) ? 0.1f : 0.9f;
            }
        return img;
    }
}

TEST(Refit, StartsAimedAtTheFront)
{
    Optimizer opt(discTarget(), config());
    EXPECT_TRUE(opt.view().isFront());
    EXPECT_EQ(opt.view().yaw, 0.0f);
    EXPECT_EQ(opt.view().pitch, 0.0f);
}

TEST(Refit, ReAimingIsANoOpWhenTheAngleIsUnchanged)
{
    Optimizer opt(discTarget(), config());
    run(opt, 2000);

    const double before = opt.error();
    EXPECT_FALSE(opt.setView(0.0f, 0.0f)) << "re-sending the current angle counted as a change";
    EXPECT_EQ(opt.error(), before);

    EXPECT_TRUE(opt.setView(0.6f, 0.0f));
}

// Turning the fit does not move a single segment, so the error it reports afterwards
// has to be the error of the same cloud seen from somewhere else -- computed fresh,
// not carried over.
TEST(Refit, ReAimingRebuildsTheErrorFromScratch)
{
    Optimizer opt(discTarget(), config());
    run(opt, 20000);

    const std::vector<Line> before = opt.lines();
    opt.setView(0.7f, -0.3f);

    ASSERT_EQ(opt.lines().size(), before.size());
    for (size_t i = 0; i < before.size(); ++i)
    {
        EXPECT_EQ(opt.lines()[i].x0, before[i].x0) << "a segment moved during the re-aim";
        EXPECT_EQ(opt.lines()[i].y1, before[i].y1);
    }

    EXPECT_NEAR(opt.error(), opt.computeFullError(), 1e-9)
        << "the running error was not rebuilt for the new angle";

    // A cloud fitted to the front, seen from somewhere else, is a scramble.
    EXPECT_DOUBLE_EQ(opt.error(), opt.startError()) << "the baseline was not re-taken";
}

// The point of the whole exercise.
TEST(Refit, ThePictureConvergesAtTheNewAngle)
{
    Optimizer opt(discTarget(), config());
    run(opt, 40000);

    opt.setView(0.8f, 0.25f);
    const double scrambled = opt.error();

    run(opt, 60000);

    // Measured at 78% of the scrambled error, and flat from there -- 300k trials move
    // it another tenth of a percent. The bound is loose because what it is asserting
    // is that the refit WORKS, not how good a 60-segment cloud can get on a 40x40
    // disc; a projection that disagreed with the camera, or a z that never mutated,
    // would sit near 100% instead.
    EXPECT_LT(opt.error(), 0.85 * scrambled)
        << "60k trials at the new angle made almost no progress";
}

// z stops being decoration once the fit turns: at a quarter turn the horizontal axis
// of the picture IS depth, and a run that never mutated z could not fit anything.
TEST(Refit, DepthIsMutatedOnlyOnceItMatters)
{
    Optimizer opt(discTarget(), config());

    for (int i = 0; i < 500; ++i)
    {
        const Mutation m = opt.propose();
        const Line &original = opt.lines()[(size_t)m.index];
        ASSERT_EQ(m.candidate.z0, original.z0) << "z moved under the front view, at trial " << i;
        ASSERT_EQ(m.candidate.z1, original.z1);
    }

    opt.setView(0.9f, 0.0f);

    int moved = 0;
    for (int i = 0; i < 500; ++i)
    {
        const Mutation m = opt.propose();
        const Line &original = opt.lines()[(size_t)m.index];
        if (m.candidate.z0 != original.z0 || m.candidate.z1 != original.z1)
            ++moved;
    }
    EXPECT_GT(moved, 100) << "z was still being held still at an angle where it matters";
}

// Unclamped, z random-walks: at a shallow angle a step in it barely moves the
// projected point, the error ties, and the trial is accepted. Left alone the cloud
// smears off into depth and stops being worth orbiting.
TEST(Refit, DepthStaysWithinTheCloud)
{
    Optimizer opt(discTarget(64), config());
    opt.setView(0.05f, 0.0f); // shallow on purpose: z is nearly free here
    run(opt, 120000);

    const float limit = 0.5f * 64.0f;
    for (const Line &l : opt.lines())
    {
        ASSERT_LE(std::fabs(l.z0), limit + 1e-3f) << "a segment wandered off in depth";
        ASSERT_LE(std::fabs(l.z1), limit + 1e-3f);
    }
}

// Half the SHORTER side, not the longer one. Under an orbit z becomes part of a
// point's screen position, so a depth box deeper than the canvas is half-width puts
// segments outside every pixel the error is summed over. Bounding by the longer side
// would let z reach +/-48 here against a canvas half-width of 24.
TEST(Refit, DepthIsBoundedByTheShorterSide)
{
    Optimizer opt(tallTarget(48, 96), config());
    opt.setView(0.05f, 0.0f);
    run(opt, 120000);

    const float limit = 0.5f * 48.0f;
    for (const Line &l : opt.lines())
    {
        ASSERT_LE(std::fabs(l.z0), limit + 1e-3f) << "depth box is wider than the canvas";
        ASSERT_LE(std::fabs(l.z1), limit + 1e-3f);
    }
}

// The reason the bound above matters, stated as the thing you actually see.
//
// traverseSegment early-outs on a bounding box that misses the canvas, so a segment
// projecting off-image deposits nothing the error can see. Every move it then makes is
// a free tie, and ties are accepted -- it cannot be pushed back in, and retirement
// never fires on it because retiring it does not lower the error either. Give it
// somewhere to hide and it stays there, drawn by the viewer as a curtain of segments
// down the side of the window and invisible to the fit.
// Sized deliberately. On a canvas small enough to be heavily over-provisioned with
// segments the dead strip empties on its own and the bug hides: at 48x96 with 400
// lines this measures 0% either way. At 120x240 with 1200 it separates cleanly --
// 10.9% parked off-canvas under the old bound against 0.0% under this one.
TEST(Refit, SegmentsDoNotAccumulateOffCanvas)
{
    const int w = 120, h = 240;
    OptimizerConfig cfg = config();
    cfg.lines = 1200;

    Optimizer opt(tallTarget(w, h), cfg);
    opt.setView(1.5707963f, 0.0f); // side-on, where z IS the horizontal screen axis
    run(opt, 150000);

    int active = 0, offCanvas = 0;
    for (const Line &l : opt.lines())
    {
        if (!l.active)
            continue;
        ++active;

        float ax, ay, bx, by;
        opt.view().project(l.x0, l.y0, l.z0, ax, ay);
        opt.view().project(l.x1, l.y1, l.z1, bx, by);

        if (std::max(ax, bx) < 0.0f || std::min(ax, bx) > (float)(w - 1) ||
            std::max(ay, by) < 0.0f || std::min(ay, by) > (float)(h - 1))
            ++offCanvas;
    }

    ASSERT_GT(active, 0);
    EXPECT_LT(100.0 * (double)offCanvas / (double)active, 3.0)
        << offCanvas << " of " << active << " active segments are parked where the fit "
        << "cannot see them";
}

// Both evaluators have to agree about the re-aimed view as well, or the incremental
// path's dirty-pixel union is being computed through a different projection than the
// deposit it is meant to cover.
TEST(Refit, BothEvaluatorsAgreeAtAnAngle)
{
    Optimizer fast(discTarget(), config());
    Optimizer ref(discTarget(), config());

    fast.setView(0.6f, -0.4f);
    ref.setView(0.6f, -0.4f);
    ASSERT_DOUBLE_EQ(fast.error(), ref.error());

    for (int i = 0; i < 1500; ++i)
    {
        const bool a = fast.step();
        const bool b = ref.stepReference();
        ASSERT_EQ(a, b) << "the two evaluators disagreed at trial " << i;
        fast.resync(); // isolate the delta question from accumulated rounding
        ASSERT_NEAR(fast.error(), ref.error(), 1e-6) << "errors diverged at trial " << i;
    }
}

// The viewer posts the angle from the render thread; the worker owns the optimiser.
TEST(Refit, RunnerAppliesAViewPostedFromAnotherThread)
{
    Runner runner(discTarget(), config(), 100000000L);
    runner.start();

    for (int i = 0; i < 400 && runner.stats().iters == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    ASSERT_GT(runner.stats().iters, 0) << "the worker never ran";

    runner.setView(0.5f, -0.2f);

    RunStats stats;
    for (int i = 0; i < 400; ++i)
    {
        stats = runner.stats();
        if (stats.yaw != 0.0f)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    EXPECT_FLOAT_EQ(stats.yaw, 0.5f) << "the worker never picked the new angle up";
    EXPECT_FLOAT_EQ(stats.pitch, -0.2f);
    runner.requestStop();
}

// A refit is normally asked for AFTER watching the run converge, which is exactly
// when the trial budget is spent. Landing the request on a worker with nothing left
// to do would scramble the picture into an angle it then had no way to resolve at.
TEST(Refit, ARefitAfterTheBudgetIsSpentGetsTrialsToUseIt)
{
    Runner runner(discTarget(), config(), 20000);
    runner.start();

    RunStats stats;
    for (int i = 0; i < 2000; ++i)
    {
        stats = runner.stats();
        if (stats.finished)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(stats.finished) << "the run never finished";
    const long settled = stats.iters;

    runner.setView(0.6f, 0.1f);

    for (int i = 0; i < 2000; ++i)
    {
        stats = runner.stats();
        if (stats.iters > settled + 5000)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }

    EXPECT_GT(stats.iters, settled) << "the refit was accepted but never worked on";
    EXPECT_FLOAT_EQ(stats.yaw, 0.6f);
    runner.requestStop();
}

TEST(Refit, LiveControlsReachTheWorker)
{
    Runner runner(discTarget(), config(), 100000000L);
    runner.start();

    for (int i = 0; i < 400 && runner.stats().iters == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));

    runner.setInk(0.25f);
    runner.setSigma(9.0f);

    RunStats stats;
    for (int i = 0; i < 400; ++i)
    {
        stats = runner.stats();
        if (stats.ink == 0.25f && stats.sigma == 9.0f)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    EXPECT_FLOAT_EQ(stats.ink, 0.25f) << "the ink slider never reached the optimiser";
    EXPECT_FLOAT_EQ(stats.sigma, 9.0f) << "the sigma slider never reached the optimiser";
    runner.requestStop();
}
