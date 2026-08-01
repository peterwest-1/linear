#include <gtest/gtest.h>

#include "camera.h"
#include "transform.h"
#include "view.h"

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

// ---------------------------------------------------------------------------
// The camera and the optimiser's copy of it
//
// ViewProjection (src/view.h) is what the optimiser fits through when the viewer
// re-aims it at an orbit. It reimplements this camera's rotation in pixel space,
// with no glm and no Vulkan, because the optimiser links neither -- so nothing but
// a test stops the two drifting apart. And drift would not look like a bug: the run
// would converge just as well to a picture that resolves at an angle nobody is
// standing at, with the front view showing a scramble either way.
//
// The property below is the one that matters. Project a 3D endpoint through the
// orbited camera, and project the same endpoint through ViewProjection and then look
// at THAT flat point head-on. Both must land on the same pixel of the window.
// ---------------------------------------------------------------------------

namespace
{
    // The flat image point ViewProjection reduces an endpoint to, seen by the same
    // camera with its rotation removed -- which is what the front view is.
    glm::vec3 projectThroughFit(const OrbitCamera &cam, float aspect,
                                const NormalizeTransform &norm, const ViewProjection &fit,
                                float ix, float iy, float iz)
    {
        float px = 0.0f, py = 0.0f;
        fit.project(ix, iy, iz, px, py);

        OrbitCamera flat = cam;
        flat.yaw = 0.0f;
        flat.pitch = 0.0f;
        return project(flat, aspect, norm, px, py, 0.0f);
    }
}

TEST(Camera, FitProjectionAgreesWithTheCameraItMirrors)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(320, 240);
    const float aspect = 16.0f / 9.0f;

    ViewProjection fit = ViewProjection::forImage(320, 240);

    const float angles[] = {-1.3f, -0.6f, 0.0f, 0.35f, 1.1f};
    const float points[][3] = {
        {0.0f, 0.0f, 0.0f},      {319.0f, 239.0f, 0.0f}, {160.0f, 120.0f, 0.0f},
        {40.0f, 200.0f, -110.0f}, {280.0f, 30.0f, 95.0f}, {12.0f, 12.0f, 160.0f},
    };

    for (float yaw : angles)
        for (float pitch : angles)
        {
            OrbitCamera cam = cameraFor(norm);
            cam.yaw = yaw;
            cam.pitch = pitch;

            fit.yaw = yaw;
            fit.pitch = pitch;

            for (const auto &p : points)
            {
                const glm::vec3 direct = project(cam, aspect, norm, p[0], p[1], p[2]);
                const glm::vec3 viaFit = projectThroughFit(cam, aspect, norm, fit, p[0], p[1], p[2]);

                EXPECT_NEAR(direct.x, viaFit.x, 1e-4f)
                    << "yaw " << yaw << " pitch " << pitch << " point " << p[0] << "," << p[1]
                    << "," << p[2];
                EXPECT_NEAR(direct.y, viaFit.y, 1e-4f)
                    << "yaw " << yaw << " pitch " << pitch << " point " << p[0] << "," << p[1]
                    << "," << p[2];
            }
        }
}

// Zoom and pan are framing, not orientation -- which is why the viewer refits on an
// orbit drag and not on a scroll. That only holds if they leave the agreement alone.
TEST(Camera, FramingDoesNotDisturbTheFitAgreement)
{
    const NormalizeTransform norm = NormalizeTransform::forImage(256, 256);
    const float aspect = 4.0f / 3.0f;

    OrbitCamera cam = cameraFor(norm);
    cam.yaw = 0.7f;
    cam.pitch = -0.4f;
    cam.zoom = 0.6f;
    cam.pan = glm::vec2(0.15f, -0.2f);

    ViewProjection fit = ViewProjection::forImage(256, 256);
    fit.yaw = cam.yaw;
    fit.pitch = cam.pitch;

    const glm::vec3 direct = project(cam, aspect, norm, 200.0f, 60.0f, -80.0f);
    const glm::vec3 viaFit = projectThroughFit(cam, aspect, norm, fit, 200.0f, 60.0f, -80.0f);
    EXPECT_NEAR(direct.x, viaFit.x, 1e-4f);
    EXPECT_NEAR(direct.y, viaFit.y, 1e-4f);
}
