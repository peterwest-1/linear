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

    // Time constant, in seconds, for easing the drawn segments toward their fitted
    // positions. 0 draws them exactly where the optimiser put them, which is what the
    // viewer did before. See MotionSmoother.
    //
    // On by default because the effect is the point of having it and off-by-default
    // would mean never seeing it without going looking; small because the useful range
    // is bounded at both ends. Below about 0.05s there is not enough lag left to read
    // as motion, and much above 0.2s the display falls far enough behind that what you
    // are watching stops being a fair picture of the fit -- at which point the RMSE in
    // the panel and the image on screen are describing different things.
    //
    // Worth knowing that it is coupled to `speed`: the lag only reads as drift while
    // few enough segments are moving at once to follow individually. Unpaced, with
    // everything in flight simultaneously, it reads as blur instead.
    float motionTau = 0.12f;

    // Ink-on-paper palette strength, 0 to 1. On by default because it is the point of
    // having it; 0 restores plain greyscale, which is the only setting where the
    // window still matches result.png pixel for pixel. See palette.h.
    float paperTint = 1.0f;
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
