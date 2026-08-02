# TODOs 

## Ready

## Completed
- [x] Documentation about implementation and algorithms etc
      README.md for orientation, build, flags and output format; docs/ALGORITHM.md
      for the ink model, the (1+1) loop, the incremental evaluator, the third
      dimension, both render paths, the threading, and the things that were
      measured and rejected.
- [x] Make it move to the new orbited area
      Let go of an orbit drag and the optimiser re-aims the fit at that angle;
      the cloud rearranges until the picture resolves from there. Toggle in the
      panel, or start pinned to the front with --no-refit.
- [x] Remove lines on side
      Segments can now retire when their ink is not earning anything, and
      --white (default 0.95) fits near-white background as paper so that the
      strokes across it become surplus in the first place.
- [x] Add dearimgui to add sliders for changing values
      Live ink and sigma, plus the run readout and the refit toggle.[]
- [x] Lines have aliasing, can this be fixed?
- [x] We want to have an option so it looks like the lines are moved by a gravitational force.
      I think this will be a bit more aesthetic (discuss this, if it will even make it look better)

### Things to _consider_ much later
- [ ] live video support (later)