# linear

Draws a picture out of straight lines.

Give it an image and it scatters a few thousand line segments across a canvas, then
spends a million trials moving them one at a time, keeping every change that makes the
result look more like the target and undoing every change that does not. There is no
edge detection and no tracing step — the picture is whatever falls out of a very long
argument between the segments about where the ink should go.

The segments are not flat. Each one has a depth as well as a position, so the cloud can
be turned; let go of an orbit drag and the optimiser re-aims at that angle and the
picture reassembles itself to resolve from where you are now standing.

<img src="assets/example.png" width="380" alt="a bear drawn in line segments">

*`assets/bear.png` at the defaults, 3M trials — 3,859 of the 4,000 segments still
earning their ink, final RMSE 18.8% of the starting scatter. Reproduce it with
`./build/linear assets/bear.png --iters 3000000`.*

## Build

Needs CMake 3.24+ and a C++17 compiler. Vulkan and `glslc` are optional — without them
the viewer is dropped and everything else still builds.

```sh
make build     # release into build/
make test      # 118 tests
make clean
```

GLFW, glm, Dear ImGui and googletest are fetched automatically at configure time.
Shaders are compiled to SPIR-V and embedded, so the binary has no runtime data files.

```sh
BUILD=build-debug CONFIG=Debug make build     # both are overridable
```

## Run

```sh
./build/linear assets/t3_sphere.png                 # headless, writes result.png
./build/linear assets/homer.png --view              # watch it, and orbit it
./build/linear assets/einstein.png --lines 8000 --ink 0.06 --iters 4000000
```

Headless runs write `<prefix>.png`, `<prefix>_lines.txt`, and a `<prefix>_progress.png`
that is overwritten as it goes so you can watch a long run from an image viewer.

In the window: **drag** to orbit, **scroll** to zoom, **F** front, **B** switch render
path, **space** pause, **S** save, **esc** quit. Everything else is on the panel.

### Options

| Flag | Default | |
|---|---|---|
| `--lines N` | 4000 | Upper bound, not a target — segments that cannot earn their ink retire. |
| `--iters N` | 1000000 | Trials, not passes. One trial moves one segment. |
| `--ink F` | 0.10 | Optical density per stroke. Darker strokes, fewer needed. |
| `--sigma F` | 16 | Mutation step in pixels. Measured optimum; see the algorithm notes. |
| `--white F` | 0.95 | Fit anything this pale as paper, so strokes across it become surplus. |
| `--seed N` | 12345 | |
| `--out PREFIX` | `result` | |
| `--adapt` | off | Rechenberg's 1/5th rule. Implemented, tested, and measurably worse. |
| `--reference` | off | The naive evaluator. ~10,000× slower, and the thing correctness is checked against. |

Viewer only:

| Flag | Default | |
|---|---|---|
| `--view` | off | Open the window. |
| `--speed N` | 5000 | Trials/sec cap, 0 unlimited. A viewing control, not a performance one. |
| `--msaa N` | 8 | Costs real frame rate on some drivers — see below. |
| `--motion F` | 0.12 | Seconds of easing on the drawn positions. 0 draws the fit exactly. |
| `--paper F` | 1 | Ink-on-paper palette. 0 is greyscale. |
| `--gpu N` | auto | |
| `--alpha-blend` | off | Start on the 8-bit blend path rather than float density. |
| `--no-refit` | off | Orbit without re-aiming the fit. |

## Output

`<prefix>_lines.txt` is one segment per line, six floats, `x0 y0 z0 x1 y1 z1`,
normalised to `[-1, 1]` with the aspect ratio preserved and ready to drop into a vertex
buffer. Retired segments are omitted, so take the count from the file rather than from
`--lines`.

## How it works

[`docs/ALGORITHM.md`](docs/ALGORITHM.md) covers the optimiser, the ink model, the
incremental evaluator, the orbit, and the two render paths — including the parts that
were measured and turned out not to work.

The source is commented on the same principle: the comments explain why a thing is the
way it is, and cite the numbers where there are numbers.

## Things worth knowing

**A segment the error cannot see is immortal.** Acceptance is "the error must not rise",
and ties count as acceptance, so a segment that deposits nothing measurable can move
freely forever and will never retire. This is why the depth box is bounded by the
canvas: give segments somewhere off-image to sit and they will sit there. It is the one
failure mode of this design that does not announce itself.

**8× MSAA is not free everywhere.** On an NVIDIA GP108 under Mesa's NVK it costs 58% of
the frame rate — 25 fps against 60 at `--msaa 2`, which looks near enough identical on
1px lines. The same scene runs at 60 fps on the Intel iGPU at 8×.

**The motion easing wants a speed cap.** It reads as drift when few enough segments are
moving to follow individually, and as blur when everything moves at once.
