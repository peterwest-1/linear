#pragma once

// A segment in 3D. Only the image-space endpoints are optimised: under orthographic
// projection with order-independent blending, z affects neither screen position nor
// the blended result, so it carries no fitness signal. It rides along purely so the
// viewer has something to orbit.
struct Line
{
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0; // image-space endpoints -- optimised
    float z0 = 0, z1 = 0;                 // free under ortho projection; viewer only
};
