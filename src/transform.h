#pragma once

#include <algorithm>

// Image space -> normalised model space.
//
// The optimiser works in pixel coordinates: x in [0, w-1], y in [0, h-1] growing
// DOWNWARD, and z spread over +/- max(w,h)/2 (see Optimizer::randomZ). The viewer
// wants a cube centred on the origin with y growing upward, which is what every
// projection matrix downstream assumes.
//
// All three axes are divided by the SAME scale. That is the whole point: it keeps
// the picture's aspect ratio, and it keeps z in the same units as x and y, so the
// depth scatter reads at the same visual scale as the image it resolves into. A
// per-axis scale would stretch the cloud and quietly ruin the effect.
//
// Deliberately free of any graphics-API types so it can be unit-tested with no
// device, no window, and no Vulkan headers present.
struct NormalizeTransform
{
    float cx = 0.0f;    // image-space centre
    float cy = 0.0f;
    float scale = 1.0f; // shared across x, y and z

    // Model-space half-extents of the image rectangle. The longer axis is 1.0 and
    // the shorter is proportionally less; the camera needs these to letterbox the
    // picture into a window of a different shape without stretching it.
    float halfW = 1.0f;
    float halfH = 1.0f;

    static NormalizeTransform forImage(int w, int h)
    {
        NormalizeTransform t;
        t.cx = 0.5f * (float)(w - 1);
        t.cy = 0.5f * (float)(h - 1);

        // The LONGER axis spans exactly [-1, 1]; the shorter one spans less, which
        // is what preserving the aspect ratio means. max(..., 1) keeps a 1x1 image
        // from dividing by zero -- degenerate, but it should not crash.
        const int span = std::max(std::max(w - 1, h - 1), 1);
        t.scale = 2.0f / (float)span;

        t.halfW = 0.5f * (float)(w - 1) * t.scale;
        t.halfH = 0.5f * (float)(h - 1) * t.scale;
        return t;
    }

    float x(float ix) const { return (ix - cx) * scale; }

    // Negated: image y grows downward, model y grows upward.
    float y(float iy) const { return -(iy - cy) * scale; }

    // Not centred -- randomZ already draws symmetrically about zero.
    float z(float iz) const { return iz * scale; }
};
