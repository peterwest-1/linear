#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "line.h"
#include "view.h"

// Rasterisation convention: pixel (i,j) has its centre at the integer coordinate
// (i,j), so a sample landing exactly on (3,4) deposits all of its weight into that
// one pixel and none into its neighbours.

namespace raster
{
    // Hands one bilinear corner to the callback, dropping it if it falls outside the
    // canvas. Skipped, never clamped -- lines are allowed to run past the border, and
    // clamping would pile their off-canvas weight onto the edge pixels as a bright rim.
    template <typename F>
    inline void splat(int ix, int iy, float weight, int w, int h, F &fn)
    {
        if (ix < 0 || iy < 0 || ix >= w || iy >= h)
            return;
        fn((size_t)iy * (size_t)w + (size_t)ix, weight);
    }
}

// Walks the segment in steps of about one pixel, splatting each sample bilinearly
// into its four neighbours and reporting (pixelIndex, weight) to `fn`. The weights of
// one in-canvas sample sum to exactly 1.
//
// Templated on the callback so the same traversal drives both "mark these pixels" and
// "deposit ink into these pixels" -- the two must visit an identical pixel set or the
// incremental evaluator's dirty list will not cover everything the deposit touches.
template <typename F>
inline void traverseSegment(float x0, float y0, float x1, float y1, int w, int h, F fn)
{
    // Nothing in the segment's bounding box overlaps the canvas, so no sample can
    // land inside. Cheap early-out that also caps the damage from a line that has
    // wandered far off-image.
    if (std::max(x0, x1) < 0.0f || std::min(x0, x1) > (float)(w - 1) ||
        std::max(y0, y1) < 0.0f || std::min(y0, y1) > (float)(h - 1))
        return;

    const float dx = x1 - x0;
    const float dy = y1 - y0;

    // +1 keeps this >= 1, so the division below is always safe and a degenerate
    // (zero-length) segment still deposits its two coincident samples.
    const int steps = (int)std::max(std::fabs(dx), std::fabs(dy)) + 1;
    const float inv = 1.0f / (float)steps;

    for (int s = 0; s <= steps; ++s)
    {
        const float t = (float)s * inv;
        const float x = x0 + dx * t;
        const float y = y0 + dy * t;

        const float fx = std::floor(x);
        const float fy = std::floor(y);
        const int ix = (int)fx;
        const int iy = (int)fy;
        const float ax = x - fx;
        const float ay = y - fy;

        raster::splat(ix, iy, (1.0f - ax) * (1.0f - ay), w, h, fn);
        raster::splat(ix + 1, iy, ax * (1.0f - ay), w, h, fn);
        raster::splat(ix, iy + 1, (1.0f - ax) * ay, w, h, fn);
        raster::splat(ix + 1, iy + 1, ax * ay, w, h, fn);
    }
}

// Walks a segment as the given view sees it. A retired segment is walked as nothing at
// all -- the check lives here, in the one place every deposit and every dirty-pixel
// mark passes through, so the two can never disagree about which segments exist.
template <typename F>
inline void traverseLine(const Line &line, const ViewProjection &view, int w, int h, F fn)
{
    if (!line.active)
        return;

    float ax = 0.0f, ay = 0.0f, bx = 0.0f, by = 0.0f;
    view.project(line.x0, line.y0, line.z0, ax, ay);
    view.project(line.x1, line.y1, line.z1, bx, by);
    traverseSegment(ax, ay, bx, by, w, h, fn);
}

// Front view, where the projection is the identity.
template <typename F>
inline void traverseLine(const Line &line, int w, int h, F fn)
{
    if (!line.active)
        return;
    traverseSegment(line.x0, line.y0, line.x1, line.y1, w, h, fn);
}

// Adds `amount` of optical density along the segment. Pass a negative amount to
// remove a line previously deposited with the positive one.
//
// `ink` holds accumulated density, a linear quantity -- it is converted to a pixel
// value only at comparison time, via exp(-density). That linearity is what makes the
// incremental evaluator possible: add-then-subtract returns the buffer to (very
// nearly) its prior state, whereas compositing pixel values in place would force a
// full re-render to remove a single line.
inline void depositLine(std::vector<float> &ink, int w, int h, const Line &line, float amount)
{
    traverseLine(line, w, h, [&](size_t i, float weight) { ink[i] += amount * weight; });
}

inline void depositLine(std::vector<float> &ink, int w, int h, const ViewProjection &view,
                        const Line &line, float amount)
{
    traverseLine(line, view, w, h, [&](size_t i, float weight) { ink[i] += amount * weight; });
}

// Converts accumulated density to a displayable value in [0,1].
// Beer-Lambert: stacked strokes darken and the result never leaves the range.
inline float shade(float density) { return std::exp(-density); }
