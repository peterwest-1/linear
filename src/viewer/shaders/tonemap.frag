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

layout(set = 0, binding = 0) uniform sampler2D densityTex;

layout(location = 0) in vec2 inUV;
layout(location = 0) out vec4 outColor;

void main()
{
    float density = texture(densityTex, inUV).r;
    float v = exp(-density);
    outColor = vec4(v, v, v, 1.0);
}
