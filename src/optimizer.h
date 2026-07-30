#pragma once

#include <cstdint>
#include <random>
#include <vector>

#include "image.h"
#include "line.h"

struct OptimizerConfig
{
    int lines = 4000;
    float ink = 0.10f;      // optical density deposited per stroke
    uint64_t seed = 12345;
    float sigma = 8.0f;     // mutation step size; fixed for now, adaptive in stage 5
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
    bool stepReference(); // stage 3: clear, re-render everything, sum every pixel

    Mutation propose();

    double error() const { return error_; }
    double startError() const { return startError_; }
    double rmse() const;
    static double rmseOf(double sse, int w, int h);

    const std::vector<Line> &lines() const { return lines_; }
    const std::vector<float> &ink() const { return ink_; }
    int width() const { return w_; }
    int height() const { return h_; }

    // Clears ink and redraws every line from scratch.
    void renderAll();

    // Sums squared error over every pixel, from the current ink buffer. The ground
    // truth the running total is checked against.
    double computeFullError() const;

    // The current state, shaded to a displayable image.
    Image render() const;

private:
    void randomEndpoints(Line &line);
    float randomZ();
    double pixelError(size_t i) const;

    int w_ = 0, h_ = 0;
    float inkPerStroke_ = 0.1f;
    float sigma_ = 8.0f;

    std::vector<float> target_;
    std::vector<float> ink_;
    std::vector<Line> lines_;
    std::mt19937 rng_;

    double error_ = 0.0;
    double startError_ = 0.0;
};
