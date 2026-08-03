#pragma once

#include <cmath>

// The orbit the optimiser is fitting to: image space -> image space, through a
// rotation of the 3D cloud.
//
// Until now the optimiser rendered the segments straight down the z axis, which is
// why z carried no fitness signal (see line.h). Rotate the cloud and that stops being
// true: at a non-zero yaw an endpoint's z moves it horizontally on screen, at a
// non-zero pitch it moves it vertically. The picture then resolves at THAT angle
// instead of the front, which is the point -- the viewer commits its camera
// orientation here and the cloud rearranges itself to suit.
//
// The chain deliberately mirrors the viewer's exactly, because "what you are looking
// at" and "what is being fitted" have to be the same thing or the reveal lands at the
// wrong angle:
//
//     NormalizeTransform  image px -> model space (y negated, uniform scale s)
//     OrbitCamera::view   Rx(pitch) * Ry(yaw)
//     orthographic        drop z, y back down the screen
//
// The scale cancels -- it is uniform across all three axes -- so this works in raw
// pixel units and never needs to know about NormalizeTransform at all. Rotation is
// about the image centre, so the front view is a no-op and the picture does not
// wander off when the fit angle changes.
//
// Free of glm and of any graphics-API type: the optimiser links neither, and this has
// to run in the headless path.
struct ViewProjection
{
    float yaw = 0.0f;   // radians, about model +Y -- matches OrbitCamera::yaw
    float pitch = 0.0f; // radians, about model +X -- matches OrbitCamera::pitch

    float cx = 0.0f; // image-space centre, the pivot
    float cy = 0.0f;

    static ViewProjection forImage(int w, int h)
    {
        ViewProjection v;
        v.cx = 0.5f * (float)(w - 1);
        v.cy = 0.5f * (float)(h - 1);
        return v;
    }

    // Front-on, and therefore an exact identity. Worth testing for rather than just
    // letting the arithmetic work out: (x - cx) + cx is NOT x in floating point, and
    // the default headless run must rasterise the same pixels it always did.
    bool isFront() const { return yaw == 0.0f && pitch == 0.0f; }

    void project(float x, float y, float z, float &px, float &py) const
    {
        if (isFront())
        {
            px = x;
            py = y;
            return;
        }

        const float cyaw = std::cos(yaw), syaw = std::sin(yaw);
        const float cpit = std::cos(pitch), spit = std::sin(pitch);

        // Into model space: y flips because image rows grow downward.
        const float mx = x - cx;
        const float my = -(y - cy);
        const float mz = z;

        // Ry(yaw) first, then Rx(pitch) -- the order OrbitCamera::view builds them in.
        const float ax = cyaw * mx + syaw * mz;
        const float az = -syaw * mx + cyaw * mz;

        const float vx = ax;
        const float vy = cpit * my - spit * az;
        // vz is dropped: the projection is orthographic, which is the whole reason
        // the front view reproduces the target exactly.

        px = cx + vx;
        py = cy - vy;
    }

    // The other direction: given a screen position and a depth along the view axis,
    // where is that point in image space?
    //
    // project() throws away vz, so there is no inverse without saying what vz should
    // be -- hence `depth` as an input rather than an output. Every screen position
    // corresponds to a whole ray, and this picks the point on it at that depth.
    //
    // Inverting in VIEW space and rotating back, rather than solving project()'s
    // equations for x and y, is what keeps it from blowing up: the forward map from
    // (x, y) to the screen at a fixed z is singular at yaw 90 degrees, where x has
    // stopped reaching the screen at all. The rotation is orthonormal at every angle.
    void unproject(float px, float py, float depth, float &x, float &y, float &z) const
    {
        if (isFront())
        {
            x = px;
            y = py;
            z = depth;
            return;
        }

        const float cyaw = std::cos(yaw), syaw = std::sin(yaw);
        const float cpit = std::cos(pitch), spit = std::sin(pitch);

        const float vx = px - cx;
        const float vy = cy - py;
        const float vz = depth;

        // Rx(-pitch) then Ry(-yaw): the transpose of the forward pair, applied in the
        // opposite order.
        const float ay = cpit * vy + spit * vz;
        const float az = -spit * vy + cpit * vz;

        const float mx = cyaw * vx - syaw * az;
        const float mz = syaw * vx + cyaw * az;

        x = mx + cx;
        y = cy - ay;
        z = mz;
    }
};
