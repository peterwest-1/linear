#pragma once

#include <cmath>
#include <vector>

#include "line.h"

// Eases the DISPLAYED segments toward where the optimiser has actually put them, so
// the cloud drifts into place instead of popping.
//
// Purely a viewer effect. The optimiser never sees these positions, saveLines and the
// final render both read the published snapshot rather than this, and --view is the
// only path that constructs one -- so a headless run, result.png and result_lines.txt
// are bit-for-bit what they were. This changes how the run LOOKS while it is running,
// and nothing else.
//
// Why it is worth having: acceptance is `after <= before` with ties accepted (see
// Optimizer::step), so even a converged run keeps churning through error-neutral
// moves forever. Drawn raw that is a finished picture that quietly crackles. Eased, it
// becomes one that drifts, which is the "moved by a force" look -- and because a
// first-order lag has no overshoot in it, the motion stops dead when the fit does
// rather than shimmering around the answer the way a spring with real inertia would.
//
// The state is keyed on LINE INDEX, which is the optimiser's own stable identity
// (Mutation::index indexes lines_ directly and the vector is never resized). It
// deliberately is not keyed on position in the vertex buffer, because
// LineRenderer::draw compacts retired segments out and that renumbers everything after
// each retirement -- smoothing against those indices would tie each segment's motion
// to unrelated segments retiring elsewhere in the picture.
class MotionSmoother
{
public:
    // Time constant in seconds: the lag reaches ~63% of the remaining distance in tau.
    // Zero disables the effect entirely, and is not merely tau very small -- see
    // advance().
    void setTau(float seconds) { tau_ = seconds > 0.0f ? seconds : 0.0f; }
    float tau() const { return tau_; }

    // How far an endpoint may move in one publish before it is treated as a jump to be
    // snapped rather than a move to be eased, in image pixels.
    //
    // This is what keeps teleports from turning into streaks. 6% of proposals relocate
    // a segment to a uniformly random position (kTeleportP), and easing one of those
    // drags a stroke clean across the portrait laying ink the whole way -- the single
    // ugliest thing this feature can do. The threshold separates the two populations
    // cleanly because they are orders apart: an ordinary nudge moves an endpoint by
    // about sigma, 16px by default, while a teleport averages roughly half the canvas.
    //
    // Judged on observed distance rather than on what the optimiser intended, because
    // the viewer only sees snapshots and cannot tell why something moved -- which is
    // the right rule anyway, since a jump is a jump however it was produced.
    void setSnapDistance(float px) { snapSq_ = px > 0.0f ? px * px : 0.0f; }

    // Forces the next advance() to snap. For anything that invalidates the displayed
    // positions wholesale rather than moving them.
    void reset() { seeded_ = false; }

    // Advances the displayed set dt seconds toward `target` and returns it. Call every
    // frame, including frames where nothing new was published: between publishes the
    // target simply holds still and the lag keeps closing on it, which is what makes
    // the motion smooth at frame rates above the publish rate rather than stepped.
    const std::vector<Line> &advance(const std::vector<Line> &target, float dt);

private:
    void easeEndpoint(float &x, float &y, float &z, float tx, float ty, float tz, float k,
                      bool snap) const;

    std::vector<Line> display_;
    float tau_ = 0.0f;
    float snapSq_ = 0.0f;
    bool seeded_ = false;
};

inline void MotionSmoother::easeEndpoint(float &x, float &y, float &z, float tx, float ty,
                                         float tz, float k, bool snap) const
{
    const float dx = tx - x, dy = ty - y, dz = tz - z;
    if (snap || (snapSq_ > 0.0f && dx * dx + dy * dy + dz * dz >= snapSq_))
    {
        x = tx;
        y = ty;
        z = tz;
        return;
    }

    x += dx * k;
    y += dy * k;
    z += dz * k;
}

inline const std::vector<Line> &MotionSmoother::advance(const std::vector<Line> &target, float dt)
{
    // Disabled: hand back the caller's own vector untouched. Returning the input rather
    // than a copy of it means the effect costs literally nothing when it is off, and
    // dropping the seed means switching it back on picks up from the truth instead of
    // easing in from wherever the cloud was when it was switched off.
    if (tau_ <= 0.0f)
    {
        seeded_ = false;
        return target;
    }

    // Nothing to ease from: first frame, a resize, or a frame that took no time. The
    // size check is belt and braces -- the line count is fixed for a run -- but a
    // mismatch here would be an out-of-bounds read rather than a cosmetic glitch.
    if (!seeded_ || display_.size() != target.size() || !(dt > 0.0f))
    {
        display_ = target;
        seeded_ = !target.empty();
        return display_;
    }

    // Framerate-independent by construction: two 8ms frames close the same fraction of
    // the gap as one 16ms frame, so the motion does not speed up on a faster machine
    // the way a fixed per-frame fraction would.
    const float k = 1.0f - std::exp(-dt / tau_);

    for (size_t i = 0; i < target.size(); ++i)
    {
        const Line &t = target[i];
        Line &d = display_[i];

        // Retiring and reviving are not movements. A revived segment comes back at a
        // fresh random position (see Optimizer::propose), so easing it in would draw a
        // stroke sweeping in from wherever it happened to die; and a segment that
        // retires stops being drawn at all, so easing its corpse achieves nothing.
        const bool changedState = d.active != t.active;
        d.active = t.active;

        if (!t.active)
        {
            d = t;
            continue;
        }

        easeEndpoint(d.x0, d.y0, d.z0, t.x0, t.y0, t.z0, k, changedState);
        easeEndpoint(d.x1, d.y1, d.z1, t.x1, t.y1, t.z1, k, changedState);
    }

    return display_;
}
