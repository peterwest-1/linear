#include <gtest/gtest.h>

#include <cmath>
#include <numeric>
#include <vector>

#include "raster.h"

namespace
{
    constexpr int W = 16;
    constexpr int H = 16;

    std::vector<float> blank() { return std::vector<float>((size_t)W * H, 0.0f); }

    float at(const std::vector<float> &ink, int x, int y) { return ink[(size_t)y * W + x]; }

    Line seg(float x0, float y0, float x1, float y1) { return Line{x0, y0, x1, y1, 0.0f, 0.0f}; }

    float total(const std::vector<float> &ink)
    {
        return std::accumulate(ink.begin(), ink.end(), 0.0f);
    }
}

// A horizontal segment along y=4 must stay entirely on row 4. Because a sample at an
// exact integer y has zero bilinear weight for the row below it, neighbouring rows
// should be untouched -- any bleed means the splat weights are wrong.
TEST(Raster, HorizontalSegmentLandsOnExpectedPixels)
{
    auto ink = blank();
    depositLine(ink, W, H, seg(2, 4, 8, 4), 1.0f);

    for (int x = 2; x <= 8; ++x)
        EXPECT_GT(at(ink, x, 4), 0.0f) << "expected ink at x=" << x;

    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            if (y != 4 || x < 2 || x > 8)
                EXPECT_FLOAT_EQ(at(ink, x, y), 0.0f) << "stray ink at (" << x << "," << y << ")";
}

// Every in-canvas sample contributes exactly 1.0 of weight spread over four pixels,
// so a fully-enclosed segment deposits (steps+1) * amount in total. This is the
// invariant that keeps density per unit length constant regardless of orientation.
TEST(Raster, TotalDepositMatchesSampleCount)
{
    auto ink = blank();
    depositLine(ink, W, H, seg(2, 4, 8, 4), 0.25f);

    const int steps = 6 + 1; // max(|dx|,|dy|) + 1
    EXPECT_NEAR(total(ink), 0.25f * (float)(steps + 1), 1e-5f);
}

TEST(Raster, DiagonalStaysOnTheDiagonal)
{
    auto ink = blank();
    depositLine(ink, W, H, seg(1, 1, 10, 10), 1.0f);

    for (int x = 1; x <= 10; ++x)
        EXPECT_GT(at(ink, x, x), 0.0f);

    // Well away from the diagonal there should be nothing at all.
    EXPECT_FLOAT_EQ(at(ink, 1, 10), 0.0f);
    EXPECT_FLOAT_EQ(at(ink, 10, 1), 0.0f);
}

// A sample landing between pixel centres splits its weight across neighbours -- this
// is the antialiasing, and it is what a nearest-pixel rasteriser would fail.
TEST(Raster, FractionalPositionSplitsWeightBilinearly)
{
    auto ink = blank();
    // Zero-length segment at a half-pixel position: two coincident samples, each
    // splitting 1.0 evenly over four neighbours.
    depositLine(ink, W, H, seg(4.5f, 6.5f, 4.5f, 6.5f), 1.0f);

    EXPECT_NEAR(at(ink, 4, 6), 0.5f, 1e-5f);
    EXPECT_NEAR(at(ink, 5, 6), 0.5f, 1e-5f);
    EXPECT_NEAR(at(ink, 4, 7), 0.5f, 1e-5f);
    EXPECT_NEAR(at(ink, 5, 7), 0.5f, 1e-5f);
    EXPECT_NEAR(total(ink), 2.0f, 1e-5f);
}

TEST(Raster, DepositingTwiceIsDarker)
{
    auto once = blank();
    depositLine(once, W, H, seg(2, 4, 8, 4), 0.5f);

    auto twice = once;
    depositLine(twice, W, H, seg(2, 4, 8, 4), 0.5f);

    const float a = shade(at(once, 5, 4));
    const float b = shade(at(twice, 5, 4));
    EXPECT_LT(b, a);
    EXPECT_GT(b, 0.0f); // Beer-Lambert never leaves [0,1]
    EXPECT_LE(b, 1.0f);
    EXPECT_NEAR(b, a * a, 1e-5f); // exp(-2d) == exp(-d)^2
}

// The property the whole incremental evaluator rests on: because density accumulates
// linearly, removing a line is just depositing its negative.
TEST(Raster, DepositThenRemoveReturnsToZero)
{
    auto ink = blank();
    const Line l = seg(1.3f, 2.7f, 13.9f, 11.2f);

    depositLine(ink, W, H, l, 0.1f);
    ASSERT_GT(total(ink), 0.0f); // it really did draw something
    depositLine(ink, W, H, l, -0.1f);

    for (size_t i = 0; i < ink.size(); ++i)
        ASSERT_LT(std::fabs(ink[i]), 1e-5f) << "residue at pixel " << i;
}

// Off-canvas samples are dropped, not folded onto the border. Clamping would show up
// as a bright rim: column 0 would collect the weight of every sample to its left.
TEST(Raster, OutOfBoundsIsSkippedNotClamped)
{
    auto ink = blank();
    depositLine(ink, W, H, seg(-20, 4, 6, 4), 1.0f);

    EXPECT_GT(at(ink, 0, 4), 0.0f);
    // The edge pixel must look like an ordinary interior pixel, not an accumulator
    // for the 20 pixels of segment that never entered the canvas.
    EXPECT_LT(at(ink, 0, 4), 2.0f * at(ink, 3, 4));
}

TEST(Raster, FullyOffCanvasSegmentDepositsNothing)
{
    auto ink = blank();
    depositLine(ink, W, H, seg(-50, -50, -20, -30), 1.0f);
    EXPECT_FLOAT_EQ(total(ink), 0.0f);

    depositLine(ink, W, H, seg(100, 100, 200, 200), 1.0f);
    EXPECT_FLOAT_EQ(total(ink), 0.0f);
}

// The mark and deposit paths share one traversal, so marking must cover everything
// depositing touches. A pixel may be marked but receive exactly zero (a sample sitting
// on an integer coordinate gives its neighbour weight 0) -- that is harmless, the
// dirty list is allowed to be a superset. The reverse would not be: a pixel that
// changes without being marked is invisible to the incremental evaluator.
TEST(Raster, MarkCoversEveryPixelDepositTouches)
{
    auto ink = blank();
    const Line l = seg(0.4f, 15.6f, 12.2f, 3.1f);
    depositLine(ink, W, H, l, 1.0f);

    std::vector<char> marked((size_t)W * H, 0);
    traverseLine(l, W, H, [&](size_t i, float) { marked[i] = 1; });

    for (size_t i = 0; i < ink.size(); ++i)
        if (ink[i] != 0.0f)
            ASSERT_TRUE(marked[i]) << "pixel " << i << " changed but was not marked";
}
