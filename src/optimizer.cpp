#include "optimizer.h"

#include <algorithm>
#include <cmath>

#include "raster.h"

namespace
{
    // Mutation mix. Teleport earns its keep well beyond its weight: a line that drifts
    // into a region already rendered correctly becomes dead weight, and teleporting is
    // the only way it gets recycled into somewhere it can still help.
    constexpr float kTeleportP = 0.06f;
    constexpr float kNudgeP = 0.49f; // move one endpoint -- rotates and rescales
    // remainder (~0.45) translates both endpoints together
}

Optimizer::Optimizer(const Image &target, const OptimizerConfig &cfg)
    : w_(target.w),
      h_(target.h),
      inkPerStroke_(cfg.ink),
      sigma_(cfg.sigma),
      target_(target.px),
      ink_((size_t)target.w * (size_t)target.h, 0.0f),
      lines_((size_t)(cfg.lines < 1 ? 1 : cfg.lines)),
      rng_((std::mt19937::result_type)cfg.seed),
      stamp_((size_t)target.w * (size_t)target.h, 0u)
{
    for (Line &line : lines_)
    {
        randomEndpoints(line);
        line.z0 = randomZ();
        line.z1 = randomZ();
    }

    renderAll();
    error_ = computeFullError();
    startError_ = error_;
}

void Optimizer::randomEndpoints(Line &line)
{
    std::uniform_real_distribution<float> x(0.0f, (float)(w_ - 1));
    std::uniform_real_distribution<float> y(0.0f, (float)(h_ - 1));
    line.x0 = x(rng_);
    line.y0 = y(rng_);
    line.x1 = x(rng_);
    line.y1 = y(rng_);
}

float Optimizer::randomZ()
{
    // Same units as x/y so the viewer can normalise all three axes together. The value
    // is arbitrary: under orthographic projection z has no effect on the rendered
    // result, so it carries no fitness signal at all.
    const float extent = (float)(w_ > h_ ? w_ : h_);
    std::uniform_real_distribution<float> z(-0.5f * extent, 0.5f * extent);
    return z(rng_);
}

Mutation Optimizer::propose()
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_int_distribution<int> pick(0, (int)lines_.size() - 1);

    Mutation m;
    m.index = pick(rng_);
    m.candidate = lines_[(size_t)m.index];

    const float roll = unit(rng_);
    if (roll < kTeleportP)
    {
        // z is deliberately left alone. It contributes nothing to the error, and
        // holding it steady keeps the viewer from flickering when a line teleports.
        randomEndpoints(m.candidate);
    }
    else
    {
        std::normal_distribution<float> gauss(0.0f, sigma_);
        const float dx = gauss(rng_);
        const float dy = gauss(rng_);

        if (roll < kTeleportP + kNudgeP)
        {
            if (unit(rng_) < 0.5f)
            {
                m.candidate.x0 += dx;
                m.candidate.y0 += dy;
            }
            else
            {
                m.candidate.x1 += dx;
                m.candidate.y1 += dy;
            }
        }
        else
        {
            m.candidate.x0 += dx;
            m.candidate.y0 += dy;
            m.candidate.x1 += dx;
            m.candidate.y1 += dy;
        }
    }

    return m;
}

void Optimizer::renderAll()
{
    std::fill(ink_.begin(), ink_.end(), 0.0f);
    for (const Line &line : lines_)
        depositLine(ink_, w_, h_, line, inkPerStroke_);
}

double Optimizer::pixelError(size_t i) const
{
    const double d = (double)shade(ink_[i]) - (double)target_[i];
    return d * d;
}

double Optimizer::computeFullError() const
{
    double sum = 0.0;
    for (size_t i = 0; i < ink_.size(); ++i)
        sum += pixelError(i);
    return sum;
}

void Optimizer::beginTrial()
{
    dirty_.clear();
    ++tick_;

    // Wraparound: tick_ back at 0 would make every stale mark from four billion trials
    // ago read as current, and pixels would silently vanish from the dirty list. One
    // clear every 2^32 trials costs nothing and removes a bug that is otherwise
    // impossible to reproduce.
    if (tick_ == 0)
    {
        std::fill(stamp_.begin(), stamp_.end(), 0u);
        tick_ = 1;
    }
}

void Optimizer::markLine(const Line &line)
{
    traverseLine(line, w_, h_, [&](size_t i, float) {
        if (stamp_[i] != tick_)
        {
            stamp_[i] = tick_;
            dirty_.push_back((int)i);
        }
    });
}

double Optimizer::dirtyError() const
{
    double sum = 0.0;
    for (int i : dirty_)
        sum += pixelError((size_t)i);
    return sum;
}

bool Optimizer::step()
{
    const Mutation m = propose();
    const Line previous = lines_[(size_t)m.index];

    // The union of the pixels the old line covers and the pixels the candidate covers.
    // Nothing outside it can change, so nothing outside it needs summing.
    //
    // The union must be DEDUPLICATED. Summing the old line's pixels and the new line's
    // pixels as two separate sets counts everything in the overlap twice, which makes
    // the delta wrong and lets the optimiser accept changes that make the image worse.
    // It still yields a picture that looks superficially plausible, which is exactly
    // what makes the bug dangerous -- hence the equivalence test.
    beginTrial();
    markLine(previous);
    markLine(m.candidate);

    const double before = dirtyError();

    depositLine(ink_, w_, h_, previous, -inkPerStroke_);
    depositLine(ink_, w_, h_, m.candidate, inkPerStroke_);

    // Summed over the same pixel set as `before`, so every unchanged contribution
    // cancels in the difference.
    const double after = dirtyError();

    if (after <= before)
    {
        lines_[(size_t)m.index] = m.candidate;
        error_ += after - before;
        return true;
    }

    depositLine(ink_, w_, h_, m.candidate, -inkPerStroke_);
    depositLine(ink_, w_, h_, previous, inkPerStroke_);
    return false;
}

bool Optimizer::stepReference()
{
    const Mutation m = propose();
    const Line previous = lines_[(size_t)m.index];

    lines_[(size_t)m.index] = m.candidate;
    renderAll();
    const double after = computeFullError();

    // error_ is exact here: the reference path recomputes it from a full render every
    // time it changes, so it never drifts and can be compared against directly.
    if (after <= error_)
    {
        error_ = after;
        return true;
    }

    lines_[(size_t)m.index] = previous;
    renderAll(); // ink must go back to matching lines_
    return false;
}

void Optimizer::resync()
{
    renderAll(); // rebuilds ink from lines_, wiping every add/subtract rounding residue
    error_ = computeFullError();
}

double Optimizer::rmseOf(double sse, int w, int h)
{
    const double n = (double)w * (double)h;
    return n > 0.0 ? std::sqrt(sse / n) : 0.0;
}

double Optimizer::rmse() const { return rmseOf(error_, w_, h_); }

Image Optimizer::render() const
{
    Image out;
    out.w = w_;
    out.h = h_;
    out.px.resize(ink_.size());
    for (size_t i = 0; i < ink_.size(); ++i)
        out.px[i] = shade(ink_[i]);
    return out;
}
