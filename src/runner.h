#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "image.h"
#include "line.h"
#include "optimizer.h"

struct RunStats
{
    long iters = 0;
    long accepted = 0;
    double rmse = 0.0;
    double startRmse = 0.0;
    float sigma = 0.0f;
    float ink = 0.0f;

    // Trials per second the worker is being held to; 0 is unlimited.
    long speed = 0;

    int activeLines = 0; // segments still in the picture
    int totalLines = 0;  // the ceiling from OptimizerConfig::lines

    // The orbit the fit is currently aimed at, in radians. Not the camera's -- the
    // camera can be anywhere; this is where the picture actually resolves.
    float yaw = 0.0f;
    float pitch = 0.0f;

    bool finished = false; // the worker has run out of trials or been stopped
};

// Owns an Optimizer and drives it on a worker thread, publishing consistent
// snapshots of the line set for a renderer to consume.
//
// The hazard this exists to remove: Optimizer::lines() hands back a reference to a
// vector the worker mutates on every accepted trial. Reading that from a render
// thread is a data race, and it would show up as occasional garbage segments rather
// than as a crash -- the worst kind of bug to chase. The Optimizer itself is
// untouched and stays single-threaded and oblivious; all the sharing lives here.
class Runner
{
public:
    Runner(const Image &target, const OptimizerConfig &cfg, long iters);
    ~Runner(); // requests stop and joins

    Runner(const Runner &) = delete;
    Runner &operator=(const Runner &) = delete;

    void start(); // spawns the worker; calling twice is a no-op

    void requestStop();
    void setPaused(bool paused);
    bool paused() const { return paused_.load(std::memory_order_relaxed); }

    // Live controls, safe to call from the render thread.
    //
    // These are REQUESTS, not calls: the Optimizer belongs to the worker and touching
    // it from here would be the data race this class exists to prevent. The newest
    // value of each wins, so a slider dragged across sixty frames leaves one pending
    // change rather than sixty queued ones -- which matters for setInk and setView,
    // where applying one costs a full re-render.
    void setSigma(float sigma);
    void setInk(float ink);
    void setView(float yaw, float pitch);

    // Throws the drawing away and starts it over from the initial scatter, with the
    // trial budget and the iteration counters back at the beginning. The settings
    // ride through untouched -- ink, sigma, speed and the fit angle are all still
    // whatever they were -- so this restarts the run, not the session.
    //
    // Applied last of the pending controls, so a slider moved in the same frame is
    // already in force for the population this scatters.
    void reset();

    // Caps the trial rate. 0 removes the cap.
    //
    // Not a performance knob -- a viewing one. Flat out, the interesting part of a
    // run is over before it can be watched: the error curve is steepest in its first
    // few thousand trials, so a refit reassembles the picture in a fraction of a
    // second and everything after that is refinement too slow to see. Holding the
    // worker to a few thousand trials a second is what makes the segments visibly
    // migrate rather than jump.
    void setSpeed(long trialsPerSecond);

    // Hands the newest published snapshot to the caller, who then owns it outright.
    // Returns false if nothing has been published since the last successful call, so
    // the renderer can skip re-uploading a vertex buffer that has not changed.
    //
    // `out` is SWAPPED, not copied: the lock is held for two pointer assignments and
    // nothing else, so the worker is never meaningfully stalled by a frame.
    bool snapshot(std::vector<Line> &out, RunStats &stats);

    // Latest stats without taking a snapshot. Cheap enough to call every frame.
    RunStats stats() const;

    struct FinalState
    {
        std::vector<Line> lines;
        Image image;
        double rmse = 0.0;
        double startRmse = 0.0;
    };

    // Stops the worker, waits for it, and returns the finished state.
    //
    // This is the only supported way to read the optimiser's own data rather than a
    // published snapshot, and it is safe for exactly one reason: once the join
    // returns there is no second thread, so no synchronisation is required. Reading
    // any of this while the worker is alive would be the data race the whole class
    // exists to prevent. Idempotent.
    FinalState finish();

    const Image &target() const { return target_; }
    int width() const { return target_.w; }
    int height() const { return target_.h; }

private:
    void workerLoop();
    void publish(bool finished);

    // Drains pending_ and hands it to the Optimizer. Worker thread only.
    void applyControls();

    // Tops the trial budget back up after a refit. Worker thread only.
    void grantRefitBudget();

    // Restarts the token bucket from empty. Worker thread only. Called wherever the
    // worker has been doing something other than stepping -- paused, finished, or
    // applying a control -- so that time does not bank up into a burst on the way
    // back in, which would defeat the point of pacing at all.
    void resetPacing();

    struct PendingControls
    {
        bool sigma = false;
        bool ink = false;
        bool view = false;
        bool speed = false;
        bool reset = false;
        float sigmaValue = 0.0f;
        float inkValue = 0.0f;
        float yaw = 0.0f;
        float pitch = 0.0f;
        long speedValue = 0;
    };

    Image target_;
    Optimizer opt_;
    long totalIters_ = 0; // worker-thread only past construction; a refit extends it
    long budget_ = 0;     // what the run was originally given, for refits to draw on

    long iters_ = 0;    // worker-thread only, no synchronisation needed
    long accepted_ = 0; // ditto

    // Pacing, all worker-owned. A token is one permitted trial; they accrue at
    // speed_ per second and are spent one per step(). Nothing else reads them, so
    // none of it needs synchronising.
    long speed_ = 0; // 0 = unlimited, and the default: only the viewer paces itself
    double tokens_ = 0.0;
    std::chrono::steady_clock::time_point lastToken_{};

    std::thread worker_;
    mutable std::mutex m_;

    // Three buffers rotate between the two threads: the worker fills `staging_`
    // outside the lock, swaps it with `published_` inside the lock, and the renderer
    // swaps `published_` into a buffer of its own. After the first couple of frames
    // none of them ever reallocates, since the line count is fixed for a run.
    std::vector<Line> published_;
    std::vector<Line> staging_;

    RunStats stats_{};
    uint64_t generation_ = 0; // bumped on every publish
    uint64_t consumed_ = 0;   // generation the renderer last took

    // Its own mutex, not m_: a control arriving from the UI has nothing to do with
    // publishing, and sharing the lock would put a slider drag in the way of the
    // renderer picking up snapshots.
    mutable std::mutex controlM_;
    PendingControls pending_;

    // Read once per trial, so it has to be cheap and lock-free. The mutex is only
    // taken when this says there is something to take it for.
    std::atomic<bool> controlsPending_{false};

    std::atomic<bool> stop_{false};
    std::atomic<bool> paused_{false};
    bool started_ = false;
};
