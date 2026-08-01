#include <gtest/gtest.h>

#include <cmath>

#include "transform.h"

// The transform is the bridge between the optimiser's pixel coordinates and every
// projection matrix downstream. It is pure arithmetic with no device involved, which
// makes it the one part of the viewer that can be pinned down properly in a test --
// so it is worth pinning down properly.

TEST(Transform, SquareImageCornersSpanTheUnitCube)
{
    const NormalizeTransform t = NormalizeTransform::forImage(192, 192);

    EXPECT_FLOAT_EQ(t.x(0.0f), -1.0f);
    EXPECT_FLOAT_EQ(t.x(191.0f), 1.0f);

    // y is negated, so the TOP of the image (y=0) is the top of the cube (+1).
    EXPECT_FLOAT_EQ(t.y(0.0f), 1.0f);
    EXPECT_FLOAT_EQ(t.y(191.0f), -1.0f);
}

TEST(Transform, CentreMapsToTheOrigin)
{
    const NormalizeTransform t = NormalizeTransform::forImage(192, 192);
    EXPECT_NEAR(t.x(95.5f), 0.0f, 1e-6f);
    EXPECT_NEAR(t.y(95.5f), 0.0f, 1e-6f);
}

// A per-axis scale would map both axes to [-1,1] and stretch a non-square image to
// fill the cube. The shared scale is what stops that.
TEST(Transform, AspectRatioIsPreservedOnNonSquareImages)
{
    const int w = 200, h = 100;
    const NormalizeTransform t = NormalizeTransform::forImage(w, h);

    // The longer axis spans the full [-1, 1].
    EXPECT_FLOAT_EQ(t.x(0.0f), -1.0f);
    EXPECT_FLOAT_EQ(t.x((float)(w - 1)), 1.0f);

    // The shorter one spans (h-1)/(w-1) of it, not all of it.
    const float span = t.y(0.0f) - t.y((float)(h - 1));
    EXPECT_NEAR(span, 2.0f * (float)(h - 1) / (float)(w - 1), 1e-5f);
    EXPECT_LT(span, 2.0f) << "the short axis was stretched to fill the cube";

    // Symmetric about the origin either way.
    EXPECT_NEAR(t.y(0.0f), -t.y((float)(h - 1)), 1e-6f);
}

TEST(Transform, TallImagesArePreservedToo)
{
    const NormalizeTransform t = NormalizeTransform::forImage(100, 200);
    EXPECT_FLOAT_EQ(t.y(0.0f), 1.0f);
    EXPECT_FLOAT_EQ(t.y(199.0f), -1.0f);

    const float span = t.x(99.0f) - t.x(0.0f);
    EXPECT_NEAR(span, 2.0f * 99.0f / 199.0f, 1e-5f);
}

// z has to share the scale with x and y or the depth scatter reads at the wrong
// visual size relative to the picture it resolves into.
TEST(Transform, ZSharesTheScaleWithXAndY)
{
    const NormalizeTransform t = NormalizeTransform::forImage(256, 256);

    // A displacement of the same number of pixels must give the same magnitude on
    // any axis.
    const float dx = t.x(100.0f) - t.x(50.0f);
    const float dy = t.y(50.0f) - t.y(100.0f); // reversed, since y is negated
    const float dz = t.z(50.0f) - t.z(0.0f);

    EXPECT_NEAR(dx, dy, 1e-6f);
    EXPECT_NEAR(dx, dz, 1e-6f);
}

// randomZ draws uniformly from +/- max(w,h)/2, so the cloud's depth should come out
// close to the same [-1,1] range as the image itself -- a cube, not a slab.
TEST(Transform, ZExtentLandsNearTheUnitRange)
{
    const int w = 256, h = 256;
    const NormalizeTransform t = NormalizeTransform::forImage(w, h);
    const float extent = (float)std::max(w, h);

    EXPECT_NEAR(t.z(0.5f * extent), 1.0f, 0.01f);
    EXPECT_NEAR(t.z(-0.5f * extent), -1.0f, 0.01f);
}

TEST(Transform, ZIsNotRecentred)
{
    const NormalizeTransform t = NormalizeTransform::forImage(192, 100);
    EXPECT_FLOAT_EQ(t.z(0.0f), 0.0f) << "z was shifted by an image-space centre";
}

// Degenerate, but a 1x1 target should not divide by zero.
TEST(Transform, SinglePixelImageIsFinite)
{
    const NormalizeTransform t = NormalizeTransform::forImage(1, 1);
    EXPECT_TRUE(std::isfinite(t.scale));
    EXPECT_TRUE(std::isfinite(t.x(0.0f)));
    EXPECT_TRUE(std::isfinite(t.y(0.0f)));
}
