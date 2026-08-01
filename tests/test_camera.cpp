#include <gtest/gtest.h>

#include "camera.h"
#include "transform.h"

// The projection chain has TWO y flips in it -- NormalizeTransform negates image y
// because image rows grow downward, and the projection negates again because Vulkan
// clip space has +Y down while glm targets OpenGL's +Y up. Getting either one wrong
// gives a mirrored or upside-down picture that still looks entirely plausible, so
// the front-view identity below is the single most valuable test in the viewer.

namespace
{
    OrbitCamera cameraFor(const NormalizeTransform &norm)
    {
        OrbitCamera cam;
        cam.halfW = norm.halfW;
        cam.halfH = norm.halfH;
        return cam;
    }

    glm::vec3 project(const OrbitCamera &cam, float aspect, const NormalizeTransform &norm,
                      float ix, float iy, float iz)
    {
        const glm::vec4 clip =
            cam.viewProj(aspect) * glm::vec4(norm.x(ix), norm.y(iy), norm.z(iz), 1.0f);
        return glm::vec3(clip) / clip.w;
    }
}

// Image row 0 must land at the TOP of the window, and column 0 at the left. In
// Vulkan's clip space that is NDC (-1, -1).
TEST(Camera, FrontViewPutsImageOriginAtTheTopLeft)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(192, 192);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    const glm::vec3 topLeft = project(cam, norm.halfW / norm.halfH, norm, 0.0f, 0.0f, 0.0f);
    EXPECT_NEAR(topLeft.x, -1.0f, 1e-5f);
    EXPECT_NEAR(topLeft.y, -1.0f, 1e-5f) << "the picture is upside down";

    const glm::vec3 bottomRight = project(cam, norm.halfW / norm.halfH, norm, 191.0f, 191.0f, 0.0f);
    EXPECT_NEAR(bottomRight.x, 1.0f, 1e-5f);
    EXPECT_NEAR(bottomRight.y, 1.0f, 1e-5f);
}

TEST(Camera, FrontViewCentresTheImageCentre)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(256, 256);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    const glm::vec3 centre = project(cam, 1.0f, norm, 127.5f, 127.5f, 0.0f);
    EXPECT_NEAR(centre.x, 0.0f, 1e-5f);
    EXPECT_NEAR(centre.y, 0.0f, 1e-5f);
}

// z carries no fitness signal and must not move anything on screen at the front
// view -- that is the premise the whole project rests on.
TEST(Camera, ZDoesNotMoveAnythingAtTheFrontView)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(192, 192);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    const glm::vec3 near = project(cam, 1.0f, norm, 40.0f, 60.0f, -90.0f);
    const glm::vec3 far = project(cam, 1.0f, norm, 40.0f, 60.0f, 90.0f);

    EXPECT_NEAR(near.x, far.x, 1e-6f) << "the projection is not orthographic";
    EXPECT_NEAR(near.y, far.y, 1e-6f) << "the projection is not orthographic";
}

// ...but it must become visible as soon as the camera turns, or there is nothing to
// orbit and the depth scatter is invisible.
TEST(Camera, ZBecomesVisibleOnceOrbited)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(192, 192);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();
    cam.yaw = 1.5707963f; // 90 degrees

    const glm::vec3 near = project(cam, 1.0f, norm, 96.0f, 96.0f, -90.0f);
    const glm::vec3 far = project(cam, 1.0f, norm, 96.0f, 96.0f, 90.0f);

    EXPECT_GT(std::fabs(near.x - far.x), 0.5f) << "orbiting revealed no depth at all";
}

TEST(Camera, DepthStaysInsideTheVulkanZeroToOneRange)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(192, 192);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();
    cam.yaw = 0.9f;
    cam.pitch = 0.6f;

    // randomZ draws over +/- max(w,h)/2, so this covers the whole cloud and then some.
    for (float z = -150.0f; z <= 150.0f; z += 10.0f)
    {
        const glm::vec3 ndc = project(cam, 1.0f, norm, 0.0f, 191.0f, z);
        EXPECT_GE(ndc.z, 0.0f) << "clipped at the near plane, z = " << z;
        EXPECT_LE(ndc.z, 1.0f) << "clipped at the far plane, z = " << z;
    }
}

// A wide window must letterbox the picture, not stretch it.
TEST(Camera, WideWindowPreservesTheImageAspect)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(192, 192);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    const float aspect = 2.0f; // window twice as wide as it is tall
    const glm::vec3 left = project(cam, aspect, norm, 0.0f, 95.5f, 0.0f);
    const glm::vec3 right = project(cam, aspect, norm, 191.0f, 95.5f, 0.0f);
    const glm::vec3 top = project(cam, aspect, norm, 95.5f, 0.0f, 0.0f);
    const glm::vec3 bottom = project(cam, aspect, norm, 95.5f, 191.0f, 0.0f);

    const float ndcWidth = right.x - left.x;
    const float ndcHeight = bottom.y - top.y;

    // A square image in a 2:1 window should occupy half the width and all the height.
    EXPECT_NEAR(ndcHeight, 2.0f, 1e-5f);
    EXPECT_NEAR(ndcWidth, 1.0f, 1e-5f) << "the image was stretched to fill the window";
}

TEST(Camera, TallWindowPreservesTheImageAspectToo)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(192, 192);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    const float aspect = 0.5f;
    const glm::vec3 left = project(cam, aspect, norm, 0.0f, 95.5f, 0.0f);
    const glm::vec3 right = project(cam, aspect, norm, 191.0f, 95.5f, 0.0f);
    const glm::vec3 top = project(cam, aspect, norm, 95.5f, 0.0f, 0.0f);
    const glm::vec3 bottom = project(cam, aspect, norm, 95.5f, 191.0f, 0.0f);

    EXPECT_NEAR(right.x - left.x, 2.0f, 1e-5f);
    EXPECT_NEAR(bottom.y - top.y, 1.0f, 1e-5f);
}

// Non-square targets must not be distorted either.
TEST(Camera, NonSquareImageIsNotDistorted)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(200, 100);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    // Window matching the image aspect exactly: it should fill the window edge to edge.
    const float aspect = norm.halfW / norm.halfH;
    const glm::vec3 topLeft = project(cam, aspect, norm, 0.0f, 0.0f, 0.0f);
    const glm::vec3 bottomRight = project(cam, aspect, norm, 199.0f, 99.0f, 0.0f);

    EXPECT_NEAR(topLeft.x, -1.0f, 1e-5f);
    EXPECT_NEAR(topLeft.y, -1.0f, 1e-5f);
    EXPECT_NEAR(bottomRight.x, 1.0f, 1e-5f);
    EXPECT_NEAR(bottomRight.y, 1.0f, 1e-5f);
}

// The reveal is "orbit away, then come back and it resolves". Coming back has to be
// exact, not approximately exact.
TEST(Camera, SnapFrontIsExactAfterArbitraryMovement)
{
    OrbitCamera cam;
    cam.orbit(137.0f, -42.0f);
    cam.zoomBy(3.0f);
    cam.panBy(25.0f, 60.0f, 800);
    ASSERT_FALSE(cam.isFrontView());

    cam.snapFront();

    EXPECT_EQ(cam.yaw, 0.0f);
    EXPECT_EQ(cam.pitch, 0.0f);
    EXPECT_EQ(cam.zoom, 1.0f);
    EXPECT_EQ(cam.pan.x, 0.0f);
    EXPECT_EQ(cam.pan.y, 0.0f);
    EXPECT_TRUE(cam.isFrontView());
}

// Dragging past vertical would flip the horizon and reverse the drag direction.
TEST(Camera, PitchIsClampedShortOfThePoles)
{
    OrbitCamera cam;
    cam.orbit(0.0f, 100000.0f);
    EXPECT_LT(cam.pitch, 1.5708f);
    cam.orbit(0.0f, -1000000.0f);
    EXPECT_GT(cam.pitch, -1.5708f);
}

// The optimiser deposits ink into a track one IMAGE pixel wide; the GPU draws lines
// one SCREEN pixel wide. Without compensating for the magnification the viewer comes
// out several times too light -- which is exactly what happened before this existed.
TEST(Camera, MagnificationIsScreenPixelsPerImagePixel)
{
    const int w = 256, h = 256;
    const NormalizeTransform norm = NormalizeTransform::forImage(w, h);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    // A 256-pixel image filling an 800-pixel-tall window is magnified 800/255.
    const float m = cam.magnification(1.0f, 800, norm.scale);
    EXPECT_NEAR(m, 800.0f / 255.0f, 1e-3f);

    // Rendering at the image's own resolution needs no correction at all.
    EXPECT_NEAR(cam.magnification(1.0f, 256, norm.scale), 256.0f / 255.0f, 1e-3f);
}

TEST(Camera, MagnificationTracksZoom)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(256, 256);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    const float atRest = cam.magnification(1.0f, 800, norm.scale);

    cam.zoom = 0.5f; // zoomed in: fewer image pixels across the window, so each is bigger
    EXPECT_NEAR(cam.magnification(1.0f, 800, norm.scale), atRest * 2.0f, 1e-3f);

    cam.zoom = 2.0f;
    EXPECT_NEAR(cam.magnification(1.0f, 800, norm.scale), atRest * 0.5f, 1e-3f);
}

// A window wider than the image is letterboxed, so the vertical extent -- and
// therefore the magnification -- must not change with width.
TEST(Camera, MagnificationIgnoresExtraWindowWidth)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(256, 256);
    OrbitCamera cam = cameraFor(norm);
    cam.snapFront();

    EXPECT_NEAR(cam.magnification(1.0f, 800, norm.scale),
                cam.magnification(3.0f, 800, norm.scale), 1e-4f);
}

TEST(Camera, ZoomIsClampedAndMultiplicative)
{
    OrbitCamera cam;
    const float start = cam.zoom;
    cam.zoomBy(1.0f);
    EXPECT_LT(cam.zoom, start) << "scrolling up should zoom in";

    for (int i = 0; i < 500; ++i)
        cam.zoomBy(1.0f);
    EXPECT_GE(cam.zoom, 0.05f);

    for (int i = 0; i < 1000; ++i)
        cam.zoomBy(-1.0f);
    EXPECT_LE(cam.zoom, 8.0f);
}
