#include "runner.h"

#include <chrono>

namespace
{
    // How often the worker hands a fresh snapshot to the renderer. A little above
    // 60fps so a vsynced frame nearly always finds something new, and far below the
    // trial rate so publishing never dominates the run.
    constexpr auto kPublishInterval = std::chrono::milliseconds(8);

    // Reading the clock every single trial would be measurable at ~65k trials/s, and
    // checking it every N is close enough -- N trials is well under a millisecond.
    constexpr long kClockCheckStride = 256;

    // While paused nothing changes, so republishing at the full rate would only make
    // the renderer re-upload an identical vertex buffer. It is still worth publishing
    // occasionally so the displayed stats stay honest rather than frozen at whatever
    // happened to be true a moment before the pause.
    constexpr auto kPausedPublishInterval = std::chrono::milliseconds(100);
}

Runner::Runner(const Image &target, const OptimizerConfig &cfg, long iters)
    : target_(target),
      opt_(target_, cfg),
      totalIters_(iters < 0 ? 0 : iters)
{
    // Publish the initial random cloud before the worker exists, so a renderer has
    // something coherent to draw on its very first frame instead of an empty buffer.
    publish(totalIters_ == 0);
}

Runner::~Runner()
{
    requestStop();
    if (worker_.joinable())
        worker_.join();
}

void Runner::start()
{
    if (started_)
        return;
    started_ = true;
    worker_ = std::thread(&Runner::workerLoop, this);
}

void Runner::requestStop() { stop_.store(true, std::memory_order_relaxed); }

void Runner::setPaused(bool paused) { paused_.store(paused, std::memory_order_relaxed); }

void Runner::publish(bool finished)
{
    // The copy happens OUTSIDE the lock. This is the expensive part -- roughly 96KB
    // for a 4000-line run -- and holding the mutex across it would hand the renderer
    // the power to stall the optimiser.
    staging_.assign(opt_.lines().begin(), opt_.lines().end());

    RunStats s;
    s.iters = iters_;
    s.accepted = accepted_;
    s.rmse = opt_.rmse();
    s.startRmse = Optimizer::rmseOf(opt_.startError(), opt_.width(), opt_.height());
    s.finished = finished;

    std::lock_guard<std::mutex> lock(m_);
    published_.swap(staging_);
    stats_ = s;
    ++generation_;
}

bool Runner::snapshot(std::vector<Line> &out, RunStats &stats)
{
    std::lock_guard<std::mutex> lock(m_);
    stats = stats_;
    if (generation_ == consumed_)
        return false;
    out.swap(published_);
    consumed_ = generation_;
    return true;
}

RunStats Runner::stats() const
{
    std::lock_guard<std::mutex> lock(m_);
    return stats_;
}

Runner::FinalState Runner::finish()
{
    requestStop();
    if (worker_.joinable())
        worker_.join();

    // Past this point the worker no longer exists, so opt_ can be read directly.
    FinalState out;
    out.lines = opt_.lines();
    out.image = opt_.render();
    out.rmse = opt_.rmse();
    out.startRmse = Optimizer::rmseOf(opt_.startError(), opt_.width(), opt_.height());
    return out;
}

void Runner::workerLoop()
{
    using clock = std::chrono::steady_clock;
    auto lastPublish = clock::now();
    long sinceClockCheck = 0;

    while (iters_ < totalIters_ && !stop_.load(std::memory_order_relaxed))
    {
        if (paused_.load(std::memory_order_relaxed))
        {
            // Sleeping rather than spinning: a paused run should not keep a core hot
            // while the user is orbiting the camera looking at the frozen state.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));

            const auto now = clock::now();
            if (now - lastPublish >= kPausedPublishInterval)
            {
                publish(false);
                lastPublish = now;
            }
            continue;
        }

        if (opt_.step())
            ++accepted_;
        ++iters_;

        if (++sinceClockCheck >= kClockCheckStride)
        {
            sinceClockCheck = 0;
            const auto now = clock::now();
            if (now - lastPublish >= kPublishInterval)
            {
                publish(false);
                lastPublish = now;
            }
        }
    }

    // Always publish the final state, whether the run completed or was cut short --
    // otherwise the last few thousand accepted trials would never reach the screen.
    publish(true);
}
