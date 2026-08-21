#include "optimizer.h"

#include <algorithm>
#include <cmath>

#include "raster.h"

namespace
{
    // Mutation mix. Teleport earns its keep well beyond its weight: a line that drifts
    // into a region already rendered correctly becomes dead weight, and teleporting is
    // the only way it gets recycled into somewhere it can still help.
    // Retire the segment: take its ink out of the picture and leave it as a spare.
    // Accepted on the same terms as every other proposal -- only if the error does not
    // rise -- so it fires exactly when a segment is doing no good where it is, and
    // never merely because there are a lot of segments. That one condition is what
    // clears the faint hatching that used to fan across the background: those strokes
    // survived only because relocating them was no better, and stepping out was not on
    // the menu.
    constexpr float kRetireP = 0.04f;
    constexpr float kTeleportP = 0.06f;
    constexpr float kNudgeP = 0.49f; // move one endpoint -- rotates and rescales
    // remainder (~0.41) translates both endpoints together

    // Rechenberg's 1/5th success rule. The idea is old and simple: if mutations are
    // being accepted often, the step is too timid and the search is leaving progress
    // on the table; if they are almost all rejected, the step is overshooting.
    // Roughly a fifth accepted is the balance point.
    //
    // MEASURED AT THE SIZE THIS PROJECT ACTUALLY RUNS -- 256x256, 4000 lines, 1M
    // trials -- IT DOES NOT WORK, which is why it is off by default. On a small
    // canvas with a few hundred lines it is roughly a wash; the failure needs a
    // heavily redundant population to appear.
    // The rule assumes the accept rate falls as the step grows. Here it RISES -- 42%
    // at sigma 8, 60% at sigma 128 -- because with thousands of segments most lines
    // are redundant, and a big step throws them clear off the canvas where they
    // deposit nothing and every later move is a free tie. So the rule reads "accepting
    // plenty, grow" all the way to its upper clamp.
    //
    // Counting only strict improvements instead of ties inverts the failure rather
    // than fixing it: those are rare enough that the rate sits under the target
    // always, and sigma collapses onto the lower clamp instead. Measured at 1M trials
    // on t2_letter: 16.8% of start pegged high, 15.7% pegged low, against 4.4% for a
    // fixed sigma of 16. There is no regime where the accept rate has a stable fixed
    // point near the step size that actually works.
    //
    // Kept, tested and available behind --adapt because it is worth being able to
    // reproduce that; not the default, because it triples the final error.
    constexpr int kWindow = 2000;      // trials between adjustments
    constexpr float kTargetRate = 0.20f;
    constexpr float kGrow = 1.15f;
    constexpr float kShrink = 0.90f;

    // The lower clamp is not decoration. Without it a run that stops accepting --
    // which is exactly what happens as it converges -- shrinks sigma geometrically
    // until every proposal is a sub-pixel nudge that changes nothing, and the
    // optimiser stalls permanently with no way back out.
    constexpr float kSigmaMin = 0.3f;

    // Default mutation step, as a fraction of the shorter side. See OptimizerConfig.
    constexpr float kSigmaFraction = 0.01f;

    // How black "black" is allowed to count as when sizing the ink. -ln(0) is
    // infinite, so a target with one pure black pixel in it would ask for infinite
    // density; 0.02 caps a single pixel's demand at 3.9, which is already darker than
    // anything the rasteriser reaches in practice.
    constexpr float kBlackFloor = 0.02f;

    // Bounds on the derived ink. The low end is a picture with almost nothing in it,
    // where the arithmetic would otherwise hand out strokes too faint to see.
    //
    // The high end is where the balance stops meaning anything: at 1.5 a single stroke
    // is already 78% of the way to black, and a target asking for more is not asking
    // for darker strokes, it is telling you it has nowhere near enough segments to be
    // drawn at all. einstein.png at 4000 lines asks for 6.7, and capping it at 1.0, 2.0
    // or 6.7 all land within 2% of each other on RMSE -- the line count is what is
    // wrong, so main says so rather than pushing the ink further.
    constexpr float kInkMin = 0.02f;
    constexpr float kInkMax = 1.5f;

    // Mean drawn stroke length as a fraction of the length placements are drawn from.
    // Not the 0.5 the seeding distribution implies: the fit shortens more segments than
    // it lengthens, and the converged populations measure 0.40 on bear.png and 0.31 on
    // homer.png. Using the seeding mean instead over-states the supply and under-inks
    // every picture -- on homer.png at 1M trials that is RMSE 0.048 against 0.039.
    constexpr float kMeanStrokeFraction = 0.35f;
}

Optimizer::Optimizer(const Image &target, const OptimizerConfig &cfg)
    : w_(target.w),
      h_(target.h),
      inkPerStroke_(cfg.ink),
      sigma_(cfg.sigma),
      // Against the SHORTER side, like zLimit: the fraction has to mean the same
      // proportion of the picture whichever way round the picture is.
      strokeLen_(cfg.strokeLen * (float)(target.w < target.h ? target.w : target.h)),
      hungerSamples_(cfg.hungerSamples < 1 ? 1 : cfg.hungerSamples),
      adaptSigma_(cfg.adaptSigma),
      target_(target.px),
      ink_((size_t)target.w * (size_t)target.h, 0.0f),
      lines_((size_t)(cfg.lines < 1 ? 1 : cfg.lines)),
      rng_((std::mt19937::result_type)cfg.seed),
      seed_((std::mt19937::result_type)cfg.seed),
      view_(ViewProjection::forImage(target.w, target.h)),
      stamp_((size_t)target.w * (size_t)target.h, 0u)
{
    // Applied once, here, rather than at every comparison: it is a property of the
    // target, and every error figure the run reports should be measured against the
    // thing actually being fitted.
    if (cfg.white < 1.0f)
        for (float &v : target_)
            if (v >= cfg.white)
                v = 1.0f;

    // Both defaults are derived from the target, and both have to be settled before the
    // first stroke is placed: the scatter below deposits ink, and balancedInk
    // reads a target that has already had its white point applied.
    if (cfg.sigma <= 0.0f)
        sigma_ = kSigmaFraction * (float)(w_ < h_ ? w_ : h_);
    if (cfg.ink <= 0.0f)
        inkPerStroke_ = balancedInk((int)lines_.size());

    scatter();
}

void Optimizer::scatter()
{
    // Every deposit in the buffer belongs to the population being thrown away. Already
    // empty on the way through the constructor; not on the way through reset().
    std::fill(ink_.begin(), ink_.end(), 0.0f);

    // Seeded one at a time, each deposited before the next is placed, so every stroke
    // is chosen against a residual that already contains the ones before it. A batch of
    // independent draws would all see the same empty canvas and pile into the same few
    // dark pixels; laying them down as they are chosen makes the scatter spread itself.
    //
    // Costs exactly what renderAll() cost, since it deposits every line once and this
    // replaces that call.
    for (Line &line : lines_)
    {
        seedLine(line, true);
        depositLine(ink_, w_, h_, view_, line, inkPerStroke_);
    }

    error_ = computeFullError();
    startError_ = error_;
}

void Optimizer::reset()
{
    // Rewound, not merely re-drawn: a reset from an untouched run retraces the same
    // trials in the same order, which makes "change one slider and watch it again" an
    // actual comparison rather than two different runs that also differ by the seed.
    rng_.seed(seed_);

    // The success rule's window is a measurement of the population just discarded, so
    // carrying it across would let the old run's accept rate move the new one's sigma.
    windowTrials_ = 0;
    windowAccepts_ = 0;

    scatter();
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

float Optimizer::balancedInk(int lineCount)
{
    double demand = 0.0;
    for (float v : target_)
        demand += -std::log((double)std::max(v, kBlackFloor));

    // Zero-length strokes are possible (the length is drawn from zero), so the supply
    // is the mean, not the maximum. strokeLen_ of 0 means placement is unbounded and
    // the seeded strokes average about a third of the diagonal; that is the one case
    // where this has to guess, and it guesses from the canvas instead.
    const double meanStroke = strokeLen_ > 0.0f
                                  ? (double)strokeLen_ * kMeanStrokeFraction
                                  : 0.35 * std::sqrt((double)w_ * w_ + (double)h_ * h_);
    const double supply = (double)std::max(lineCount, 1) * meanStroke;

    const double ink = supply > 0.0 ? demand / supply : (double)kInkMax;

    // Ratio, not difference: the balance is linear in the line count, so a target
    // asking for twice the ceiling would balance with twice the segments. Rounded UP,
    // because a count truncated down still asks for a shade more ink than the ceiling
    // allows and would report a shortfall against itself.
    if (ink > (double)kInkMax && meanStroke > 0.0)
        balancedLines_ = (int)std::ceil(demand / ((double)kInkMax * meanStroke));

    return (float)std::clamp(ink, (double)kInkMin, (double)kInkMax);
}

float Optimizer::shortfall(size_t i) const
{
    // Positive when the render is LIGHTER than the target wants -- the pixel is owed
    // ink. Negative means it has already been overdrawn, and another stroke through it
    // would only make things worse.
    return (float)shade(ink_[i]) - target_[i];
}

size_t Optimizer::hungriestPixel()
{
    std::uniform_int_distribution<size_t> pix(0, ink_.size() - 1);

    size_t best = pix(rng_);
    if (hungerSamples_ <= 1)
        return best; // plain uniform: no extra draws, no exp() calls

    float bestShortfall = shortfall(best);
    for (int i = 1; i < hungerSamples_; ++i)
    {
        const size_t candidate = pix(rng_);
        const float s = shortfall(candidate);
        if (s > bestShortfall)
        {
            bestShortfall = s;
            best = candidate;
        }
    }
    return best;
}

void Optimizer::seedLine(Line &line, bool withZ)
{
    if (strokeLen_ <= 0.0f)
    {
        // Length limiting off: the old canvas-wide draw, kept so --stroke 0 really is
        // the previous behaviour and not an approximation of it.
        randomEndpoints(line);
        if (withZ)
        {
            line.z0 = randomZ();
            line.z1 = randomZ();
        }
        line.active = true;
        return;
    }

    const size_t anchor = hungriestPixel();
    const float ax = (float)(anchor % (size_t)w_);
    const float ay = (float)(anchor / (size_t)w_);

    // Uniform angle, uniform length, centred on the anchor. Nothing here knows which
    // way the target's edges run and it deliberately does not try to: a stroke that
    // starts across an edge is turned onto it by ordinary endpoint nudges, and an
    // orientation prior baked in here would be a second, worse edge detector competing
    // with the one the fit already is.
    std::uniform_real_distribution<float> angle(0.0f, 6.28318531f);
    std::uniform_real_distribution<float> length(0.0f, strokeLen_);
    const float theta = angle(rng_);
    const float half = 0.5f * length(rng_);
    const float dx = std::cos(theta) * half;
    const float dy = std::sin(theta) * half;

    // Placed in SCREEN space and carried back into image space, because the residual it
    // was chosen against is a screen-space buffer. The projection is orthographic and
    // linear, so whatever depth each endpoint is given, the segment still projects onto
    // exactly the stroke chosen here.
    //
    // Under the front view unproject is the identity and `withZ` is false, so passing
    // the existing z through returns it untouched -- which is what the front view
    // requires (see propose).
    const float d0 = withZ ? randomZ() : line.z0;
    const float d1 = withZ ? randomZ() : line.z1;
    view_.unproject(ax - dx, ay - dy, d0, line.x0, line.y0, line.z0);
    view_.unproject(ax + dx, ay + dy, d1, line.x1, line.y1, line.z1);

    // A depth drawn inside the box can still come back out of it once the rotation
    // mixes it with screen x, and zLimit is load-bearing (see the note there). Clamping
    // shifts where the stroke lands by a few pixels at steep angles; it is a proposal
    // either way and is judged on what it does to the error.
    const float limit = zLimit();
    line.z0 = std::clamp(line.z0, -limit, limit);
    line.z1 = std::clamp(line.z1, -limit, limit);
    line.active = true;
}

float Optimizer::randomZ()
{
    // Same units as x/y so the viewer can normalise all three axes together. Under the
    // front view the value is arbitrary -- an orthographic projection down z gives it
    // no effect on the rendered result at all. It only becomes a real coordinate once
    // the fit is aimed somewhere else.
    //
    // Drawn over the same box nudgeZ clamps to, so a teleport or a revival cannot
    // place a segment somewhere an ordinary step is forbidden to reach. See zLimit.
    const float limit = zLimit();
    std::uniform_real_distribution<float> z(-limit, limit);
    return z(rng_);
}

float Optimizer::nudgeZ(float z)
{
    std::normal_distribution<float> gauss(0.0f, sigma_);

    // Clamped to the depth the initial cloud occupies. At a shallow angle z barely
    // moves a projected endpoint, so a step in it is very nearly free -- the error
    // ties and the trial is accepted -- and over a million trials an unclamped
    // coordinate random-walks until the cloud is a smear reaching off in depth. The
    // clamp costs the fit nothing (any picture reachable with a deep z is reachable
    // within the box) and keeps the thing orbitable, which is the point of having a z
    // at all.
    const float limit = zLimit();
    return std::clamp(z + gauss(rng_), -limit, limit);
}

void Optimizer::noteOutcome(bool accepted)
{
    if (!adaptSigma_)
        return;

    ++windowTrials_;
    windowAccepts_ += accepted ? 1 : 0;
    if (windowTrials_ < kWindow)
        return;

    const float rate = (float)windowAccepts_ / (float)windowTrials_;
    sigma_ *= rate > kTargetRate ? kGrow : kShrink;

    // Upper bound is half the longer side: a step that size can already move an
    // endpoint anywhere on the canvas, so growing further only wastes trials on
    // proposals that land off-image.
    const float sigmaMax = 0.5f * (float)(w_ > h_ ? w_ : h_);
    sigma_ = std::max(kSigmaMin, std::min(sigma_, sigmaMax));

    windowTrials_ = 0;
    windowAccepts_ = 0;
}

Mutation Optimizer::propose()
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    std::uniform_int_distribution<int> pick(0, (int)lines_.size() - 1);

    // z is a real coordinate only when the fit is aimed off the front. Leaving it
    // alone under the front view is not an optimisation: there it changes nothing the
    // error can see, so every z step ties and is accepted, and the cloud would diffuse
    // in depth for no gain. It also keeps the default run's draw sequence what it has
    // always been.
    const bool zMatters = !view_.isFront();

    Mutation m;
    m.index = pick(rng_);
    m.candidate = lines_[(size_t)m.index];

    // A retired segment has no position to nudge -- it deposits nothing, so a step in
    // x or y would be a trial spent comparing nothing with nothing. Its one useful
    // move is to come back somewhere it can help, which is what makes the retired set
    // a pool of spares rather than a graveyard.
    if (!m.candidate.active)
    {
        seedLine(m.candidate, zMatters);
        return m;
    }

    const float roll = unit(rng_);
    if (roll < kRetireP)
    {
        // Endpoints are left exactly where they are: if this is accepted the segment
        // still remembers where it was, and if it is rejected nothing has moved.
        m.candidate.active = false;
    }
    else if (roll < kRetireP + kTeleportP)
    {
        // z is held steady under the front view, where re-rolling it costs a draw and
        // buys nothing except a viewer that flickers in depth on every teleport.
        seedLine(m.candidate, zMatters);
    }
    else
    {
        std::normal_distribution<float> gauss(0.0f, sigma_);
        const float dx = gauss(rng_);
        const float dy = gauss(rng_);

        if (roll < kRetireP + kTeleportP + kNudgeP)
        {
            if (unit(rng_) < 0.5f)
            {
                m.candidate.x0 += dx;
                m.candidate.y0 += dy;
                if (zMatters)
                    m.candidate.z0 = nudgeZ(m.candidate.z0);
            }
            else
            {
                m.candidate.x1 += dx;
                m.candidate.y1 += dy;
                if (zMatters)
                    m.candidate.z1 = nudgeZ(m.candidate.z1);
            }
        }
        else
        {
            m.candidate.x0 += dx;
            m.candidate.y0 += dy;
            m.candidate.x1 += dx;
            m.candidate.y1 += dy;
            if (zMatters)
            {
                // One shared offset, so a translation stays a translation in all three
                // axes rather than shearing the segment in depth.
                const float dz = gauss(rng_);
                const float limit = zLimit();
                m.candidate.z0 = std::clamp(m.candidate.z0 + dz, -limit, limit);
                m.candidate.z1 = std::clamp(m.candidate.z1 + dz, -limit, limit);
            }
        }
    }

    return m;
}

void Optimizer::renderAll()
{
    std::fill(ink_.begin(), ink_.end(), 0.0f);
    for (const Line &line : lines_)
        depositLine(ink_, w_, h_, view_, line, inkPerStroke_);
}

int Optimizer::activeLines() const
{
    int n = 0;
    for (const Line &line : lines_)
        n += line.active ? 1 : 0;
    return n;
}

void Optimizer::setSigma(float sigma)
{
    // Nothing rendered depends on it, so there is nothing to rebuild -- the next
    // proposal simply steps further or less far.
    sigma_ = std::max(kSigmaMin, sigma);
}

void Optimizer::setInk(float ink)
{
    if (ink <= 0.0f || ink == inkPerStroke_)
        return;
    inkPerStroke_ = ink;

    // ink_ is the sum of deposits made at the OLD weight. Scaling the buffer would get
    // the same answer for a fraction of the cost, but it would also scale the
    // accumulated rounding drift along with it; re-rendering is a handful of
    // milliseconds on a user-driven change and leaves no residue.
    renderAll();
    error_ = computeFullError();
}

bool Optimizer::setView(float yaw, float pitch)
{
    if (yaw == view_.yaw && pitch == view_.pitch)
        return false;
    view_.yaw = yaw;
    view_.pitch = pitch;

    // The segments have not moved, but where they land has, so every pixel is stale.
    renderAll();
    error_ = computeFullError();

    // Rebaselined deliberately -- see the note in the header.
    startError_ = error_;
    return true;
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
    traverseLine(line, view_, w_, h_, [&](size_t i, float) {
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

    depositLine(ink_, w_, h_, view_, previous, -inkPerStroke_);
    depositLine(ink_, w_, h_, view_, m.candidate, inkPerStroke_);

    // Summed over the same pixel set as `before`, so every unchanged contribution
    // cancels in the difference.
    const double after = dirtyError();

    if (after <= before)
    {
        lines_[(size_t)m.index] = m.candidate;
        error_ += after - before;
        noteOutcome(true);
        return true;
    }

    depositLine(ink_, w_, h_, view_, m.candidate, -inkPerStroke_);
    depositLine(ink_, w_, h_, view_, previous, inkPerStroke_);
    noteOutcome(false);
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
        noteOutcome(true);
        return true;
    }

    lines_[(size_t)m.index] = previous;
    renderAll(); // ink must go back to matching lines_
    noteOutcome(false);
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
