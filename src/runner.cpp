#include "runner.h"

#include <algorithm>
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

    // The most banked time a paced worker may spend in one go. Without a cap, a run
    // held at 500 trials/s and left paused for a minute would come back owed 30,000
    // trials and burn through them instantly -- which is exactly the jump the pacing
    // exists to remove.
    constexpr double kMaxBurstSeconds = 0.1;

    // Bounds on how long the worker sleeps waiting for its next token. The floor
    // keeps it from spinning at high rates; the ceiling keeps stop, pause and
    // control changes responsive at very low ones.
    constexpr auto kMinPacingSleep = std::chrono::microseconds(500);
    constexpr auto kMaxPacingSleep = std::chrono::microseconds(5000);
}

Runner::Runner(const Image &target, const OptimizerConfig &cfg, long iters)
    : target_(target),
      opt_(target_, cfg),
      totalIters_(iters < 0 ? 0 : iters),
      budget_(totalIters_)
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

void Runner::setSigma(float sigma)
{
    std::lock_guard<std::mutex> lock(controlM_);
    pending_.sigma = true;
    pending_.sigmaValue = sigma;
    controlsPending_.store(true, std::memory_order_relaxed);
}

void Runner::setInk(float ink)
{
    std::lock_guard<std::mutex> lock(controlM_);
    pending_.ink = true;
    pending_.inkValue = ink;
    controlsPending_.store(true, std::memory_order_relaxed);
}

void Runner::setView(float yaw, float pitch)
{
    std::lock_guard<std::mutex> lock(controlM_);
    pending_.view = true;
    pending_.yaw = yaw;
    pending_.pitch = pitch;
    controlsPending_.store(true, std::memory_order_relaxed);
}

void Runner::reset()
{
    std::lock_guard<std::mutex> lock(controlM_);
    pending_.reset = true;
    controlsPending_.store(true, std::memory_order_relaxed);
}

void Runner::setSpeed(long trialsPerSecond)
{
    std::lock_guard<std::mutex> lock(controlM_);
    pending_.speed = true;
    pending_.speedValue = trialsPerSecond < 0 ? 0 : trialsPerSecond;
    controlsPending_.store(true, std::memory_order_relaxed);
}

void Runner::resetPacing()
{
    tokens_ = 0.0;
    lastToken_ = std::chrono::steady_clock::now();
}

void Runner::applyControls()
{
    PendingControls p;
    {
        std::lock_guard<std::mutex> lock(controlM_);
        p = pending_;
        pending_ = PendingControls{};
        // Cleared under the lock, so a request that lands between the copy and the
        // clear cannot be dropped -- it would have to wait for the mutex first, and
        // will then set the flag again.
        controlsPending_.store(false, std::memory_order_relaxed);
    }

    if (p.sigma)
        opt_.setSigma(p.sigmaValue);
    if (p.ink)
        opt_.setInk(p.inkValue);
    if (p.speed)
        speed_ = p.speedValue;

    // Only a real change earns more trials -- re-sending the angle the fit already
    // holds must not top the budget up, or a finished run could be kept alive
    // indefinitely by a UI that posts every frame.
    if (p.view && opt_.setView(p.yaw, p.pitch))
        grantRefitBudget();

    // Last, so that anything else arriving in the same batch is already in force for
    // the population it scatters -- and so the counters below are not immediately
    // overwritten by the refit grant above.
    if (p.reset)
    {
        opt_.reset();
        // The whole budget again, counted from zero. Anything a refit added along the
        // way goes with it: that budget was granted to resolve a picture that no
        // longer exists.
        iters_ = 0;
        accepted_ = 0;
        totalIters_ = budget_;
    }

    // Applying a control can take a while -- setInk, setView and reset all re-render
    // the whole ink buffer -- and that time must not be owed back as trials. After
    // them, not before, or the re-render is exactly what banks up.
    resetPacing();
}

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
    s.sigma = opt_.sigma();
    s.ink = opt_.inkPerStroke();
    s.speed = speed_;
    s.activeLines = opt_.activeLines();
    s.totalLines = (int)opt_.lines().size();
    s.yaw = opt_.view().yaw;
    s.pitch = opt_.view().pitch;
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
    resetPacing();

    const auto publishIfDue = [&](clock::time_point now, clock::duration interval, bool finished) {
        if (now - lastPublish < interval)
            return;
        publish(finished);
        lastPublish = now;
    };

    // Runs until stopped rather than until the trials are spent. Exhausting the budget
    // used to end the thread, which was fine when the finished cloud was only there to
    // be looked at -- but re-aiming the fit is something you do AFTER watching it
    // converge, and a dead worker would take the request and never act on it. Idling
    // here costs a 5ms sleep and keeps the run controllable for as long as the window
    // is open.
    while (!stop_.load(std::memory_order_relaxed))
    {
        // Controls are honoured whatever the run is doing -- paused, converging or
        // long finished -- and published straight away rather than waiting out an
        // interval, so the window never sits on a picture the settings disagree with.
        if (controlsPending_.load(std::memory_order_relaxed))
        {
            applyControls();
            publish(iters_ >= totalIters_);
            lastPublish = clock::now();
        }

        if (paused_.load(std::memory_order_relaxed) || iters_ >= totalIters_)
        {
            // Sleeping rather than spinning: a paused or finished run should not keep
            // a core hot while the user is orbiting the camera looking at it.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            resetPacing(); // time spent idle is not trials owed

            publishIfDue(clock::now(), kPausedPublishInterval, iters_ >= totalIters_);
            continue;
        }

        // Pacing. Skipped entirely when unpaced, so the headless-speed path keeps its
        // original shape -- no clock read, no branch beyond this one.
        if (speed_ > 0)
        {
            const auto now = clock::now();
            tokens_ += (double)speed_ * std::chrono::duration<double>(now - lastToken_).count();
            lastToken_ = now;
            tokens_ = std::min(tokens_, (double)speed_ * kMaxBurstSeconds);

            if (tokens_ < 1.0)
            {
                // Publishing has to happen here as well as at the stride check below.
                // That check only fires every 256 trials, which at 500 trials/s is
                // half a second -- long enough for the window to look hung, and the
                // slower the run is paced the worse it would get.
                publishIfDue(now, kPublishInterval, false);

                const auto due = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::duration<double>(1.0 / (double)speed_));
                std::this_thread::sleep_for(std::clamp(due, kMinPacingSleep, kMaxPacingSleep));
                continue;
            }
            tokens_ -= 1.0;
        }

        if (opt_.step())
            ++accepted_;
        ++iters_;

        // Same drift correction the headless loop applies. Kept in the drivers rather
        // than inside step() -- see the note on Optimizer::kResyncInterval.
        if (iters_ % Optimizer::kResyncInterval == 0)
            opt_.resync();

        if (++sinceClockCheck >= kClockCheckStride)
        {
            sinceClockCheck = 0;
            publishIfDue(clock::now(), kPublishInterval, false);
        }
    }

    // Always publish the final state, whether the run completed or was cut short --
    // otherwise the last few thousand accepted trials would never reach the screen.
    publish(true);
}

void Runner::grantRefitBudget()
{
    // A refit needs trials to act on. Asking for one after the budget is spent -- the
    // usual case, since watching it converge is what prompts the orbit -- would
    // otherwise scramble the picture into an angle it then had no way to resolve at.
    // Granting the same budget the run started with is the honest reading of "fit this
    // one too", and the iteration counter keeps climbing so it stays obvious that more
    // work was done.
    if (iters_ >= totalIters_)
        totalIters_ = iters_ + budget_;
}
