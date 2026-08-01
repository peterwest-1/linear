#pragma once

#include <atomic>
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

    Image target_;
    Optimizer opt_;
    long totalIters_ = 0;

    long iters_ = 0;    // worker-thread only, no synchronisation needed
    long accepted_ = 0; // ditto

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

    std::atomic<bool> stop_{false};
    std::atomic<bool> paused_{false};
    bool started_ = false;
};
