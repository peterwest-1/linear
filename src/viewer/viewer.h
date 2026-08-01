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

    // Trials per second, 0 for unlimited.
    //
    // Paced by default, unlike the headless run, because the viewer exists to be
    // watched. The number comes from the shape of a refit rather than from taste.
    // Measured on assets/t3_sphere.png at the defaults, re-aiming a converged run to
    // yaw 0.8 / pitch 0.25 recovers 13% of the scrambled error in the first 2k
    // trials, 46% by 10k and 84% by 50k; the remaining 16% takes another 750k. So the
    // reassembly worth looking at is essentially the first 50k trials, and unpaced --
    // around 39k trials/s on this machine -- that is over in a second and a bit.
    //
    // 5000 stretches those 50k trials across ten seconds. It also means a full 1M
    // trial run no longer completes in half a minute, which is the trade: the panel's
    // slider spans 100 to unlimited, and --speed 0 restores the old behaviour.
    long speed = 5000;

    // Requested multisample count, clamped to what the device supports. 1 disables it
    // and restores the hard-edged rasterisation the viewer had before.
    int msaa = 8;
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
