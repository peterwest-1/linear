#pragma once

#include <string>

#include "image.h"
#include "optimizer.h"
#include "runner.h"

struct ViewerOptions
{
    long iters = 1000000;
    std::string outPrefix = "result";
    int gpuIndex = -1;

    // Start on the spec's 8-bit alpha-blend path rather than float density
    // accumulation. Both are always available at runtime via the B key; this just
    // picks the starting mode, which makes the two comparable from a script.
    bool startAlphaBlend = false;

    // Start with the fit pinned to the front, so orbiting only moves the camera and
    // the picture stays where it was -- the original behaviour, and still the way to
    // see the cloud scramble as you turn it. The panel toggles this at runtime.
    bool noRefit = false;
};

// Opens a window and runs the optimiser on a worker thread, drawing the line set
// live. Returns 0 on success and fills `out` with the finished state so the caller
// can save it through the same path the headless run uses.
//
// Blocks until the window is closed -- NOT until the optimiser finishes. Running out
// of trials leaves the window open so the finished cloud can still be orbited, which
// is the whole payoff. Closing the window early keeps the partial result rather than
// discarding it.
int runViewer(const Image &target, const OptimizerConfig &cfg, const ViewerOptions &opt,
              Runner::FinalState &out);
