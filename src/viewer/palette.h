#pragma once

// The viewer's ink-on-paper look.
//
// Pure #000 on #FFF is what makes a line drawing read as a computer image rather than
// as something drawn: real ink is not black, it is a very dark warm brown, and real
// paper is not white. Shifting both by a few percent is the whole change, and it costs
// two mixes in the fragment shaders.
//
// STRICTLY a viewer effect. It is applied after exp(-density), so the density buffer --
// which IS Optimizer::ink_, see DensityTarget -- is untouched, and result.png is
// written by the CPU renderer and never sees any of this. The fit cannot be affected
// by it even in principle.
//
// It does break one thing deliberately, and tonemap.frag's header says so: the window
// no longer matches result.png, because the PNG is 8-bit greyscale and this is not
// grey. That is what the tint control is for -- at 0 the mapping is the identity and
// the old pixel-for-pixel comparison is back, so the guarantee is suspended rather
// than lost.
//
// These values are MIRRORED as constants in tonemap.frag and line.frag. GLSL has no
// way to include a C++ header and the project does not run glslc with -I, so the
// duplication is deliberate and the two ends carry comments pointing at each other.
// Change one, change all three.
namespace palette
{
    // #F6F2EA. Warm, and only about 4% off white -- enough to stop reading as "screen"
    // and not enough to read as "sepia filter".
    constexpr float kPaper[3] = {0.9647f, 0.9490f, 0.9176f};

    // #1A1512. Dark warm brown. Costs a little contrast against true black, which is
    // the point: a stroke that bottoms out at pure black looks printed, not drawn.
    constexpr float kInk[3] = {0.1020f, 0.0824f, 0.0706f};

    // Paper colour at a given tint, for the swapchain clear that backs the alpha path.
    // The shaders do the same interpolation from the same ends, so the two render
    // paths stay in agreement at every tint and not merely at 0 and 1.
    inline float paperAt(int channel, float tint)
    {
        return 1.0f + (kPaper[channel] - 1.0f) * tint;
    }
}
