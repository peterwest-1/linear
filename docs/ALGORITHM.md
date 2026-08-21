# How linear works

The whole program is one loop: pick a segment, propose a change to it, keep the change
if the picture got no worse. Everything else is either making that loop fast enough to
run a million times, or making its output worth looking at.

## The ink model

Segments do not paint pixels. They deposit **optical density**, which accumulates
linearly, and density is converted to a visible value only at comparison time:

```
shade(d) = exp(-d)          // raster.h
```

That is Beer–Lambert: each stroke absorbs a fixed fraction of what is left, so strokes
stack and darken without ever leaving `[0, 1]` and without needing a clamp.

The linearity is not an aesthetic choice, it is what makes the optimiser possible.
Because `ink[i] += amount` commutes and inverts, a segment can be removed from the
buffer by depositing `-amount` along it. Compositing pixel *values* in place would make
removing one segment require re-rendering all of them.

Rasterisation walks the segment in `max(|dx|, |dy|) + 1` steps, bilinearly splatting
each sample into its four neighbouring pixels. The weights of one in-canvas sample sum
to exactly 1, so how much a sample deposits does not depend on where it falls within a
pixel — only on how many samples there are.

Note that the step count is the *Chebyshev* length, not the Euclidean one, so a diagonal
segment lays down about 1/√2 as much density per unit of visible length as an
axis-aligned one of the same length. The optimiser never sees this as a bias, because it
only ever compares a rendered result against the target and has no notion of a segment's
"correct" darkness — but it is worth knowing before treating `ink` as a physical unit.

### How much ink a stroke should carry

`--ink` is the exchange rate between a stroke and the darkness it buys, and the right
rate is a property of the *target*, not a constant. Left at 0 — the default — it is
derived, by balancing two quantities that are both in the same unit, density summed over
pixels:

```
demand = sum over pixels of -ln(target)        // what Beer-Lambert needs to shade them
supply = lines x mean-stroke-length x ink      // what the population can lay down
ink    = demand / supply,  clamped to [0.02, 1.5]
```

The mean drawn stroke is 0.35 of the length placements are drawn from — measured on the
converged populations (0.40 on `bear.png`, 0.31 on `homer.png`), not assumed from the
seeding distribution, which the fit shortens more than it lengthens.

Getting this wrong is invisible in the error, which is why it was wrong for so long.
Under-inked, the darks stay grey however long it runs — and a smoothly, uniformly wrong
picture is a thing RMSE rather likes. Over-inked, every stroke overshoots and the fit
spends its trials cancelling its own marks. At 1M trials on `bear.png` the old fixed 0.10
scores RMSE 0.070 and leaves the blacks at 35% grey; the derived 0.36 scores 0.044 and
reaches 17%. On the 1200×1200 `homer.png`, where the balance asks for 1.39, the gap is
0.177 against 0.039 — four and a half times.

Above the ceiling the answer is not more ink. `einstein.png` at 4000 lines asks for 6.7,
and capping it at 1.0, 2.0 or 6.7 lands within 2% of the same RMSE: the line count is
what is wrong, and the run says so rather than drawing black slashes.

```
note: 4000 segments cannot supply this target's darkness; it balances at about 17964 (--lines)
```

## The optimiser

A **(1+1) evolution strategy**: a population of one, no crossover. Crossover is omitted
on purpose — the landscape is close to separable, since each segment contributes to the
error almost independently, so recombining two solutions mostly produces incoherent
offspring.

Every trial is three beats, and the split between them is load-bearing:

```
Mutation m = propose();   // consumes RNG
bool ok    = evaluate(m); // consumes NO RNG
apply(m) or revert(m);
```

Keeping the RNG out of evaluation is what lets two evaluators be compared. Seeded
identically, the naive and incremental paths see the *same proposals in the same order*,
so any divergence in the accept/reject sequence is a real disagreement about the error
rather than a different draw. That is the basis of the equivalence tests.

### The mutation mix

| | | |
|---|---|---|
| retire | 4% | Take the segment out of the picture, leaving it as a spare. Endpoints untouched. |
| teleport | 6% | Re-place the segment somewhere else — see [placement](#where-a-stroke-goes). |
| nudge | 49% | Move **one** endpoint by `N(0, sigma)` — the only operator that rotates or rescales. |
| translate | ~41% | Move both endpoints by the same offset, preserving length and angle. |

Teleport earns far more than its 6% suggests. A segment that drifts into a region
already rendered correctly is dead weight, and teleporting is the only way it gets
recycled somewhere it can still help.

A retired segment has no position worth nudging, so its only available move is to come
back somewhere useful — which is what makes the retired set a pool of spares rather than
a graveyard.

### Where a stroke goes

Placement is one routine, used three times: for the initial scatter, for a teleport, and
for bringing a retired segment back. It answers two questions.

**How long?** Uniform in `[0, --stroke × shorter-side]`, centred on the anchor, at a
uniform angle. The old code drew both endpoints independently over the whole canvas,
which averages *half the diagonal* — and a chord that long is nearly always wrong. It
crosses regions that wanted nothing, and the error it adds there is spread thin enough
that no single nudge can pay it back, so it survives as one more strand of the hair that
fans across the background. The bound is on placement only: nudging an endpoint can
still grow a segment without limit, and the ones spanning a real edge do exactly that.

**Where?** On a pixel the render is currently too *light* for. `--hunger N` draws N
pixels at random and keeps the one with the largest shortfall — a tournament rather than
a proper CDF over the residual, because the exact thing needs a prefix sum rebuilt every
trial and picks-between-twelve gets most of the benefit for twelve `exp()` calls. At
`--hunger 1` it degenerates to a uniform draw.

The initial scatter deposits each stroke as it is chosen, so every placement is judged
against a residual that already contains the ones before it. Choosing all of them
against the same empty canvas would pile the lot into whichever few pixels are darkest.

Both together, at 1M trials on `bear.png`: RMSE 0.070 → 0.062, and the background haze
drops by half. They also make the run **4.5× faster** — 363k trials/s against 80k on the
same machine — because a trial's cost is proportional to the length of the two segments
it rasterises, and these segments are short.

Placement happens in *screen* space — the residual it reads is a screen-space buffer —
and is carried back into image space through `ViewProjection::unproject`. The projection
is orthographic, so whatever depth each endpoint is handed, the segment still projects
onto exactly the stroke that was chosen.

### The acceptance rule, and why it matters more than it looks

```
accept if (error_after <= error_before)
```

**Ties are accepted**, and that single `=` shapes the behaviour of the whole program.

It is what lets retirement work: retiring a segment that is doing no good leaves the
error unchanged, so it is accepted, and surplus strokes clear themselves out with no
special-case rule. It is also why a converged run never truly stops moving — there is a
permanent churn of error-neutral changes, which is what the viewer's motion easing turns
from a crackle into a drift.

And it is the source of the one failure mode this design has. A segment that deposits
nothing the error can measure ties on *every* move, so it can wander freely forever and
retirement will never fire on it, because retiring it does not lower the error either.
Give segments somewhere invisible to sit and they will sit there permanently. See
[the third dimension](#the-third-dimension) for where this actually bit.

### The paper white point

`--white 0.95` fits any target value at or above 0.95 as exactly 1.0.

Without it, "remove the strokes from the background" is not a thing the optimiser can be
asked for, because on most photographs the background is not white. On
`assets/t3_sphere.png` it is 246/255 = 0.965, which calls for an optical density of
−ln(0.965) = 0.036 spread across it — about a third of one stroke per pixel. The faint
strokes fanning across that background are not failures; they *are* that density, laid
down as sparsely as the rasteriser allows, and every one of them is lowering the error.
Retirement will never touch them, because retiring them makes the error worse.

Raising the white point says the background is paper and should stay paper. Then those
strokes really are contributing nothing, and ordinary retirement clears them.

## The incremental evaluator

The naive evaluator re-renders every segment and sums every pixel per trial. It is
roughly four orders of magnitude slower, and it is retained as `--reference` because it
is what correctness is measured against.

The fast path evaluates only the pixels that can change: the union of the pixels the old
segment covers and the pixels the candidate covers. Nothing outside that union can
differ, so nothing outside it needs summing.

**The union must be deduplicated.** Summing the old segment's pixels and the new
segment's pixels as two sets double-counts the overlap, which makes the delta wrong and
lets the optimiser accept changes that make the image worse. It still produces a picture
that looks superficially plausible, which is exactly what makes it dangerous — hence the
equivalence tests rather than eyeballing.

Dedup uses a stamp array rather than a hash set: a pixel counts as marked when
`stamp[i] == tick`, and bumping `tick` invalidates every mark from every previous trial
at once. O(1) to test and set, no allocation, no per-trial clearing. A hash set here
would dominate the runtime.

Two details that only matter over long runs:

- **Drift.** Thousands of add/subtract cycles accrete float rounding into the running
  error. `resync()` rebuilds it from scratch every 200,000 trials — cheap next to the
  trials in between, and the only thing keeping the reported error honest. It is
  deliberately *not* called inside `step()`, so that a test measuring drift over a fixed
  number of trials does not silently start measuring the interval instead.
- **Tick wraparound.** At `tick == 0` every stale mark from four billion trials ago would
  read as current and pixels would vanish from the dirty list. One array clear every
  2³² trials removes a bug that is otherwise impossible to reproduce.

## The third dimension

Each segment has `z0`/`z1` as well as `x`/`y`. Under the default front view the
projection is orthographic straight down z, so **z has no effect on the error at all**.

That means z is not merely useless at the front — it is actively hazardous, because
every change to it ties, and every tie is accepted. Left alone the cloud would diffuse
in depth for no gain. So z is mutated only once the fit is aimed off-front
(`zMatters = !view.isFront()`), and the front view is tested for explicitly rather than
letting the arithmetic work out, because `(x − cx) + cx` is not `x` in floating point
and a headless run must rasterise exactly the pixels it always did.

### Bounding the depth box

z is clamped to **half the shorter side of the image**, and that specific bound is the
fix for a real bug.

Under an orbit a point's depth becomes part of its screen position — at yaw 90° the
projection is literally `screen_x = cx + z`. A depth box deeper than the canvas is
half-wide therefore projects segments clean off the image. Bounding by half the *longer*
side put the walls at ±258 on a 387×516 target against a canvas half-width of 194,
leaving a 64px dead strip down each side.

That strip was a trap, for the reason given above: the rasteriser early-outs on a
bounding box that misses the canvas, so a segment there deposits nothing the error can
see, every move it makes is a free tie, and retirement never fires on it. Measured at
yaw −266°, it settled at 9.6% of active segments and 62,000 pixels of line that the
viewer drew and the fit was blind to — still there after two million trials, as two
dense vertical curtains down the sides of the window.

Bounding by the shorter side leaves nowhere to hide: 0.1% and 179px. The fit gets
*better*, not worse — RMSE at 2M trials went 0.06774 → 0.06203 — because those segments
come back and do work. It costs nothing, because z beyond the canvas edge projects
nowhere the error is summed over in the first place.

### Re-aiming

`setView(yaw, pitch)` rotates the projection about the image centre. The segments have
not moved, but where they land has, so the ink buffer and the error are rebuilt from
scratch. The baseline is rebuilt too: the target has not changed but the *goal* has, and
a "% of start" measured against a baseline from a different viewing angle would be
comparing two unrelated numbers.

The projection chain deliberately mirrors the viewer's exactly, because "what you are
looking at" and "what is being fitted" have to be the same thing or the picture resolves
at the wrong angle.

## Rendering

The CPU renderer is the reference: deposit every active segment into a density buffer,
then `exp(-density)`. That is what `result.png` is.

The viewer has two paths, both live at runtime on the **B** key, kept that way so the
claim that they agree stays checkable rather than being a comment.

- **Density** (default) accumulates raw density into a float attachment under additive
  blending, then resolves with `exp(-density)` in a fullscreen pass. The attachment *is*
  `Optimizer::ink_` computed by the GPU the same way the CPU computes it, so the front
  view reproduces the CPU render by construction rather than by coincidence — measured
  at 1.0% mean absolute difference against a headless run of the same seed. Addition
  commutes, so order-independence is structural.
- **Alpha blend** draws each segment at constant alpha. Blending a black source over
  white n times gives `(1−α)ⁿ`; the CPU gives `exp(−n·ink)`. Those are the same curve
  exactly when `α = 1 − exp(−ink)`, which is what the host passes in. So this is
  Beer–Lambert too, in the continuum. In theory it loses that at an 8-bit destination;
  measured, the difference is under one grey level.

Multisampling the density attachment is not cosmetic. Density is linear, so averaging N
samples of it *is* coverage-weighted deposition — a segment covering three of eight
samples contributes three eighths of `ink` to that pixel, which is what the CPU's
bilinear splat approximates. Resolving there makes the GPU render more faithful to
`shade()`, not merely smoother.

Neither path applies an sRGB encode, deliberately: `savePNG` multiplies by 255 with no
encode and `loadImage` divides by 255 with no decode, so the pipeline treats
gamma-encoded values as linear throughout. Adding a conversion in one place only would
make the window disagree with the PNG.

## Threading

`Optimizer` contains no threading primitives at all. It is a plain single-threaded
object that does not know it is being driven from a worker thread.

All the sharing lives in `Runner`, which owns the optimiser and runs it on a
`std::thread`:

- **Controls are requests, not calls.** Moving a slider writes into a pending-controls
  struct and sets an atomic flag; the worker checks that flag once per trial and drains
  it on its own thread. The optimiser is only ever touched from one thread.
- **Restarting is a control like any other.** The panel's reset button and the viewer's
  `R` key post through the same channel, and the worker applies them last of the batch,
  so a slider moved in the same frame is already in force for the population the reset
  scatters. `Optimizer::reset()` rewinds the RNG to the configured seed as well as
  re-scattering, which makes a reset a replay: left alone, the restarted run retraces
  the one it discarded, trial for trial. The settings are deliberately not part of it —
  ink, sigma, speed and the fit angle all survive, which is what makes "change one
  value and watch the same run again" a real comparison.
- **Snapshots are swapped, not shared.** The worker fills a staging buffer, swaps it with
  the published one under the lock, and the renderer swaps that into a buffer it owns.
  The lock is held for two pointer assignments.

The hazard being avoided is that `Optimizer::lines()` hands back a reference to a vector
the worker mutates on every accepted trial. Reading it from the render thread would be a
data race that surfaces as occasional garbage segments rather than a crash — the worst
kind to chase. The payoff is that the optimiser stays trivially testable: the whole
suite hammers it headlessly with no synchronisation anywhere.

## Things that were measured and rejected

**Adaptive sigma** (Rechenberg's 1/5th success rule) is implemented, tested, and off by
default, because at the size this project runs it makes convergence roughly three times
worse.

The rule assumes the accept rate falls as the step grows. Here it *rises* — 42% at
sigma 8, 60% at sigma 128 — because with thousands of segments most are redundant, and a
big step throws them clear off the canvas where they deposit nothing and every later move
is a free tie. So the rule reads "accepting plenty, grow" all the way to its clamp.
Counting only strict improvements inverts the failure rather than fixing it: those are
rare enough that sigma collapses onto the *lower* clamp instead. Measured at 1M trials on
`t2_letter`: 16.8% of starting RMSE pegged high, 15.7% pegged low, against 4.4% for a
fixed sigma of 16. There is no regime where the accept rate has a stable fixed point near
a step size that works.

It is kept because being able to reproduce that result is worth more than deleting the
code.

**Fixed sigma 16** was where it was because of a sweep, not taste. At 1M trials on a
256×256 target, final RMSE as a percentage of start:

| sigma | 2 | 4 | 8 | 16 | 32 | 64 | 128 |
|---|---|---|---|---|---|---|---|
| % of start | 12.4 | 8.5 | 5.6 | **4.4** | 6.9 | 12.2 | 17.9 |

That sweep is still correct and no longer applies. It was measured when a placement
could land anywhere on the canvas, so the step had to be big enough to drag an endpoint
across the picture to somewhere useful. Now that a stroke starts roughly where it
belongs, the step's job is refinement, and 16 mostly destroys work — at 1M trials on
`bear.png`, RMSE 0.0439 / 0.0452 / 0.0501 / 0.0543 at sigma 4 / 6 / 16 / 32.

The optimum tracks the size of the *picture*, not the pixel grid: on the 1200px
`homer.png` sigma 12 beats sigma 4 by a wide margin, and on the 387px `bear.png` it is
the other way round. Hence the default of a hundredth of the shorter side, and the
lesson that a constant in pixels was never going to be right for both.

## Tests

138 of them, and the ones that matter are not the happy paths:

- **Equivalence** — the incremental and naive evaluators must produce identical
  accept/reject sequences from the same seed, at the front view and at an angle. This is
  what catches a dirty-list that does not cover everything the deposit touches.
- **Depth** — that z stays inside its box, and that segments do not accumulate where the
  fit cannot see them. Both use a *non-square* target on purpose: on a square one, half
  the shorter side and half the longer side are the same number, which is precisely how
  the off-canvas bug got in.
- **Placement and ink** — that strokes land where the ink is owed, that the length
  bound holds at placement but does not cap growth, and that the derived ink halves when
  the segments double. None of this is visible in the error: a badly placed, wrongly
  inked run does not fail, it converges to a worse picture and reports a plausible RMSE
  while doing it, which is how the old defaults survived as long as they did.
- **Camera** — the projection chain has two y-flips in it (image rows grow downward,
  Vulkan clip space has +Y down). Getting either wrong gives a mirrored picture that
  looks entirely plausible.

The suite links `linear_core` only, so it runs with no Vulkan, no window, and no GPU.
