#version 450

// Beer-Lambert, verbatim: this is shade() from raster.h.
//
//     inline float shade(float density) { return std::exp(-density); }
//
// The accumulation pass built a density buffer the same way depositLine() does, so
// applying exp(-d) here makes the front view the optimiser's actual output rather
// than something that merely resembles it.
//
// No sRGB encode, deliberately. savePNG multiplies by 255 with no encode and
// loadImage divides by 255 with no decode, so the whole pipeline treats
// gamma-encoded values as linear. Adding a conversion here alone would make the
// window disagree with result.png.
//
// The paper tint below DOES make the window disagree with result.png, which is why
// it is a control and not a constant: at tint 0 this function is exactly the
// greyscale it always was, and the pixel-for-pixel comparison against a headless run
// of the same seed still holds. Everything above the mix is untouched -- the density
// sample and exp(-d) are the optimiser's own arithmetic, and the tint is applied to
// the result rather than to anything the fit depends on.

layout(set = 0, binding = 0) uniform sampler2D densityTex;

layout(push_constant) uniform Push
{
    float tint; // 0 = greyscale, 1 = full ink on paper
} pc;

// MIRRORED from palette.h. Change one, change all three (see line.frag).
const vec3 kPaper = vec3(0.9647, 0.9490, 0.9176); // #F6F2EA
const vec3 kInk = vec3(0.1020, 0.0824, 0.0706);   // #1A1512

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

void main()
{
    float density = texture(densityTex, inUV).r;
    float v = exp(-density);

    // v is the shade: 0 is saturated ink, 1 is bare paper. So the tinted image is the
    // same curve read against two colours instead of against black and white.
    outColor = vec4(mix(vec3(v), mix(kInk, kPaper, v), pc.tint), 1.0);
}
