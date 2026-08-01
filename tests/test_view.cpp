#include <gtest/gtest.h>

#include <cmath>

#include "view.h"

// ViewProjection is what makes "fit the picture to the angle you are looking from"
// mean anything: it is the optimiser's copy of the viewer's camera. If the two
// disagree the run still converges perfectly well -- to a picture that resolves at
// some angle nobody is standing at. tests/test_camera.cpp checks the agreement
// against the real camera; this file checks the projection on its own terms.

namespace
{
    constexpr float kPi = 3.14159265358979f;

    ViewProjection view(float yaw, float pitch, int w = 64, int h = 64)
    {
        ViewProjection v = ViewProjection::forImage(w, h);
        v.yaw = yaw;
        v.pitch = pitch;
        return v;
    }
}

// Not "close to the identity" -- exactly it. The default headless run goes through
// this call for every sample of every stroke, and a projection that returned x+1e-7
// would quietly rasterise a different pixel set than the one the equivalence tests
// were written against.
TEST(View, FrontViewIsExactlyTheIdentity)
{
    const ViewProjection v = view(0.0f, 0.0f);
    EXPECT_TRUE(v.isFront());

    const float xs[] = {0.0f, 1.0f, 12.5f, 31.5f, 63.0f, -8.25f, 400.0f};
    for (float x : xs)
        for (float y : xs)
        {
            float px = 0.0f, py = 0.0f;
            v.project(x, y, 17.0f, px, py);
            EXPECT_EQ(px, x);
            EXPECT_EQ(py, y);
        }
}

// z is what the front view cannot see. Off the front it moves the point, and that is
// the entire reason the optimiser starts mutating z once the fit is re-aimed.
TEST(View, DepthMovesThePointOnceTheViewTurns)
{
    const ViewProjection front = view(0.0f, 0.0f);
    float ax = 0.0f, ay = 0.0f, bx = 0.0f, by = 0.0f;
    front.project(20.0f, 20.0f, -30.0f, ax, ay);
    front.project(20.0f, 20.0f, +30.0f, bx, by);
    EXPECT_EQ(ax, bx) << "depth moved the point under an orthographic front view";
    EXPECT_EQ(ay, by);

    const ViewProjection turned = view(0.5f, 0.0f);
    turned.project(20.0f, 20.0f, -30.0f, ax, ay);
    turned.project(20.0f, 20.0f, +30.0f, bx, by);
    EXPECT_GT(std::fabs(bx - ax), 1.0f) << "depth still carries no signal after a yaw";
}

// A quarter turn about Y swaps which axis reaches the screen horizontally: x stops
// mattering and z takes over completely. Worth pinning because a transposed or
// negated rotation still produces a plausible-looking picture at small angles.
TEST(View, QuarterTurnSwapsXForZ)
{
    const ViewProjection v = view(0.5f * kPi, 0.0f);
    const float cx = v.cx, cy = v.cy;

    float px = 0.0f, py = 0.0f;
    v.project(cx + 20.0f, cy, 0.0f, px, py);
    EXPECT_NEAR(px, cx, 1e-4f) << "x still moved the point after a quarter turn";
    EXPECT_NEAR(py, cy, 1e-4f);

    v.project(cx, cy, 20.0f, px, py);
    EXPECT_NEAR(px, cx + 20.0f, 1e-4f) << "z did not take over the horizontal axis";
    EXPECT_NEAR(py, cy, 1e-4f);
}

// Pitch is the vertical counterpart, and the sign of it is the half of this that is
// easy to get backwards -- image rows grow downward, model y grows upward.
TEST(View, PitchMovesDepthVertically)
{
    const ViewProjection v = view(0.0f, 0.3f);
    const float cx = v.cx, cy = v.cy;

    float px = 0.0f, py = 0.0f;
    v.project(cx, cy, 20.0f, px, py);
    EXPECT_NEAR(px, cx, 1e-4f) << "a pure pitch moved the point sideways";
    EXPECT_GT(py, cy) << "pitching down did not push the near end down the image";
}

// The pivot is the image centre, so the picture turns in place rather than swinging
// out of frame. Without this a refit would start by dragging every segment back.
TEST(View, RotationIsAboutTheImageCentre)
{
    for (float yaw : {-1.2f, -0.4f, 0.4f, 1.2f})
        for (float pitch : {-0.7f, 0.0f, 0.7f})
        {
            const ViewProjection v = view(yaw, pitch);
            float px = 0.0f, py = 0.0f;
            v.project(v.cx, v.cy, 0.0f, px, py);
            EXPECT_NEAR(px, v.cx, 1e-4f);
            EXPECT_NEAR(py, v.cy, 1e-4f);
        }
}

// Orthographic, therefore rigid: the projection may foreshorten but it must never
// change the scale of what stays in the projection plane. A perspective divide
// creeping in here would break the premise the whole optimiser rests on.
TEST(View, VerticalScaleSurvivesAYaw)
{
    const ViewProjection v = view(0.9f, 0.0f);

    float ax = 0.0f, ay = 0.0f, bx = 0.0f, by = 0.0f;
    v.project(v.cx, v.cy - 10.0f, -25.0f, ax, ay);
    v.project(v.cx, v.cy + 10.0f, -25.0f, bx, by);
    EXPECT_NEAR(by - ay, 20.0f, 1e-4f) << "a yaw rescaled the vertical axis";

    v.project(v.cx, v.cy - 10.0f, 25.0f, ax, ay);
    v.project(v.cx, v.cy + 10.0f, 25.0f, bx, by);
    EXPECT_NEAR(by - ay, 20.0f, 1e-4f) << "depth changed the vertical scale";
}

TEST(View, CentreComesFromTheImageSize)
{
    const ViewProjection v = ViewProjection::forImage(320, 200);
    EXPECT_FLOAT_EQ(v.cx, 159.5f);
    EXPECT_FLOAT_EQ(v.cy, 99.5f);
}
