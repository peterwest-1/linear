#pragma once

#include <cstdint>
#include <random>
#include <vector>

#include "image.h"
#include "line.h"
#include "view.h"

struct OptimizerConfig
{
    // An upper bound, not a target: segments that cannot earn their ink retire, and
    // the run finishes with however many are actually pulling their weight. See
    // Line::active.
    int lines = 4000;
    float ink = 0.10f;      // optical density deposited per stroke
    uint64_t seed = 12345;
    // Mutation step size, in pixels. 16 is not arbitrary: sweeping it at 1M trials on
    // a 256x256 target gives 12.4% / 8.5% / 5.6% / 4.4% / 6.9% / 12.2% / 17.9% of the
    // starting RMSE at sigma 2 / 4 / 8 / 16 / 32 / 64 / 128. Clearly unimodal, with
    // the optimum around here.
    float sigma = 16.0f;

    // Paper white. Target values at or above this are fitted as 1.0.
    //
    // Without it "remove the strokes from the background" is not a thing the optimiser
    // can be asked for, because on most photographs the background is not white. On
    // assets/t3_sphere.png it is 246/255 = 0.965, which wants an optical density of
    // -ln(0.965) = 0.036 spread across it -- about a third of one stroke's worth per
    // pixel. The long strokes fanning across the background are not surplus segments
    // failing to find anywhere better; they ARE that density, laid down as sparsely as
    // the rasteriser's bilinear splatting allows, and every one of them is lowering
    // the error. Retiring them raises it, so retirement alone will never fire on them.
    //
    // Raising the white point says the background is paper and should be left as
    // paper. Then the strokes there really are contributing nothing, and the ordinary
    // retirement rule clears them out with no special case.
    //
    // 0.95 -- anything within five percent of paper white is paper. Measured across
    // the assets it is a no-op on the two that are already pure white behind the
    // subject (t1_shapes, t2_letter) and on the one photograph with no near-white
    // pixel in it at all (einstein), and it is what clears the background on the two
    // where the "paper" is actually a light grey (t3_sphere at 0.965, homer). Set
    // --white 1 to fit the target exactly as given.
    float white = 0.95f;

    // Rechenberg's 1/5th success rule. OFF by default because it measurably makes
    // convergence worse on this problem -- see the long note in optimizer.cpp. Kept
    // because it is in the spec, it is tested, and being able to reproduce the result
    // is worth more than deleting it.
    bool adaptSigma = false;
};

// A proposed replacement for one line. Produced by propose(), which is the only thing
// that touches the RNG -- see the note on Optimizer::step.
struct Mutation
{
    int index = 0;
    Line candidate;
};

// A (1+1) evolution strategy: mutate one line, keep the change if the error dropped,
// otherwise revert. Population of one, no crossover -- the fitness landscape is close
// to separable, since each line contributes to the error almost independently, so
// recombining two solutions mostly produces incoherent offspring.
class Optimizer
{
public:
    Optimizer(const Image &target, const OptimizerConfig &cfg);

    // One trial. Both evaluators follow the same three beats:
    //
    //     Mutation m = propose(rng);   // consumes RNG
    //     bool ok    = evaluate(m);    // consumes NO RNG
    //     apply(m) or revert(m);
    //
    // Keeping the RNG out of evaluation is what makes the two paths comparable: seeded
    // identically they see the same proposals in the same order, so any divergence in
    // the accept/reject sequence is a real disagreement about the error, not just a
    // different draw. Both return true if the mutation was accepted.
    bool step();          // stage 4: evaluate over only the pixels that can change
    bool stepReference(); // stage 3: clear, re-render everything, sum every pixel

    Mutation propose();

    // How often a driver should call resync(). Lives here because the drift it
    // corrects is this class's own, but it is deliberately NOT applied inside step():
    // a test that measures drift over a fixed number of trials would silently start
    // measuring the interval instead of the drift.
    static constexpr long kResyncInterval = 200000;

    float sigma() const { return sigma_; }
    float inkPerStroke() const { return inkPerStroke_; }

    // Live controls, for a driver with a UI attached. Each is a no-op when handed the
    // value it already holds, so a slider that has not moved costs nothing.
    void setSigma(float sigma);

    // Rebuilds the ink buffer: every deposit in it was made with the old amount, so
    // scaling the stroke weight means re-rendering to stay consistent with lines_.
    void setInk(float ink);

    // Re-aims the fit at a new orbit angle. The picture will now resolve when the
    // cloud is seen from (yaw, pitch) rather than from the front, and the segments
    // migrate over the following trials to make that true.
    //
    // Rebaselines startError(): the target has not changed but the goal has, and a
    // "% of start" measured against a baseline from a different viewing angle would be
    // comparing two unrelated numbers.
    // Returns false if the angle was already the one asked for, so a caller can tell a
    // real re-aim from a request that changed nothing.
    bool setView(float yaw, float pitch);
    const ViewProjection &view() const { return view_; }

    double error() const { return error_; }
    double startError() const { return startError_; }
    double rmse() const;
    static double rmseOf(double sse, int w, int h);

    const std::vector<Line> &lines() const { return lines_; }
    // How many of them are not retired. lines().size() is the ceiling; this is the
    // count that actually reaches the picture.
    int activeLines() const;
    const std::vector<float> &ink() const { return ink_; }
    // Pixels touched by the most recent incremental trial, deduplicated.
    const std::vector<int> &dirty() const { return dirty_; }
    int width() const { return w_; }
    int height() const { return h_; }

    // Clears ink and redraws every line from scratch.
    void renderAll();

    // Re-renders and recomputes the running error from scratch, discarding the
    // rounding drift that thousands of add/subtract cycles accumulate. Cheap relative
    // to the trials between calls, and the only thing keeping error() honest over a
    // long run.
    void resync();

    // Sums squared error over every pixel, from the current ink buffer. The ground
    // truth the running total is checked against.
    double computeFullError() const;

    // The current state, shaded to a displayable image.
    Image render() const;

private:
    void randomEndpoints(Line &line);

    // Half-depth of the box the cloud is allowed to occupy, in pixels.
    //
    // Half the SHORTER side, not the longer one. Under an orbit a point's z becomes
    // part of its screen position -- at yaw 90 the projection is screen_x = cx + z --
    // so a z box deeper than the canvas is half-width projects segments clean off the
    // image. On a 387x516 target the old bound of half the longer side put the walls
    // at +/-258 against a canvas half-width of 194, leaving a 64px strip down each
    // side where a segment lands outside every pixel the error is summed over.
    //
    // That strip is not merely wasteful, it is a trap. traverseSegment early-outs on a
    // bounding box that misses the canvas, so a segment out there deposits nothing the
    // error can see; every move it then makes is a free tie, and ties are accepted. It
    // cannot be pushed back in, and retirement never fires on it because retiring it
    // does not lower the error either. Measured at yaw -266, it settled at about a
    // tenth of the active segments and 60k pixels of line that the viewer draws and
    // the fit is blind to -- the vertical curtains down both sides of the window.
    //
    // Bounding the box by the shorter side means the whole cloud projects inside the
    // canvas at any yaw and pitch, so there is nowhere to hide: a surplus segment is
    // now visibly surplus and the ordinary retirement rule clears it. Costs the fit
    // nothing for the same reason the clamp itself does -- any picture reachable with
    // a deeper z is reachable within the box.
    float zLimit() const { return 0.5f * (float)(w_ < h_ ? w_ : h_); }

    float randomZ();
    // Gaussian step for a z coordinate, clamped to the depth the cloud started in.
    // Only ever called when the view gives z something to say about the error.
    float nudgeZ(float z);
    double pixelError(size_t i) const;

    // Feeds one trial's verdict to the 1/5th success rule. Called from both step()
    // and stepReference() -- if only one adapted, the two evaluators would drift
    // apart in their proposals and the equivalence tests would stop comparing like
    // with like.
    void noteOutcome(bool accepted);

    // Starts a fresh dirty list. Bumping the tick invalidates every mark from every
    // previous trial at once, so the stamp array never needs clearing.
    void beginTrial();
    void markLine(const Line &line);
    double dirtyError() const;

    int w_ = 0, h_ = 0;
    float inkPerStroke_ = 0.1f;
    float sigma_ = 8.0f;
    bool adaptSigma_ = true;

    // Rolling window for the success rule.
    int windowTrials_ = 0;
    int windowAccepts_ = 0;

    std::vector<float> target_;
    std::vector<float> ink_;
    std::vector<Line> lines_;
    std::mt19937 rng_;

    // The angle the fit is aimed at. Front by default, so a headless run rasterises
    // exactly what it always has.
    ViewProjection view_;

    // Deduplication for the incremental evaluator. A pixel counts as marked when
    // stamp_[i] == tick_, which is O(1) to test and set with no allocation and no
    // per-trial clearing. A hash set would dominate the runtime.
    std::vector<uint32_t> stamp_;
    std::vector<int> dirty_;
    uint32_t tick_ = 0;

    double error_ = 0.0;
    double startError_ = 0.0;
};
