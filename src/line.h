#pragma once

// A segment in 3D.
//
// Under the front view -- orthographic, straight down z, order-independent blending --
// z affects neither screen position nor the blended result, so it carries no fitness
// signal and rides along purely so the viewer has something to orbit. That stops being
// true the moment the fit angle moves off front: see view.h.
struct Line
{
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0; // image-space endpoints -- optimised
    float z0 = 0, z1 = 0;                 // free under the front view; optimised when orbited

    // Retired segments deposit no ink and are not drawn or exported.
    //
    // The line count is an upper bound, not a target. A run converges long before it
    // has a use for every segment, and the surplus has to go SOMEWHERE -- with nowhere
    // useful left, they end up strewn across the background as the faint diagonal
    // hatching that used to fan out around the subject. Letting a segment step out
    // entirely is the only move that removes that ink rather than relocating it.
    //
    // Retirement is not permanent: a retired segment is a spare the optimiser can
    // teleport back in wherever it would help, which is what keeps it from being a
    // one-way ratchet down to nothing.
    bool active = true;
};
