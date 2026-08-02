#version 450

// Black ink at a constant alpha.
//
// Blending a black source over a white target n times gives (1-alpha)^n, and the CPU
// rasteriser gives exp(-n * ink) -- see shade() in raster.h. Those are the same curve
// exactly when alpha = 1 - exp(-ink), which is what the host passes in. So this is
// Beer-Lambert, in the continuum.
//
// In theory it stops being Beer-Lambert at the 8-bit destination: each blend
// subtracts alpha * dst, so below roughly 1/(510*alpha) the product rounds to zero
// and the pixel stops darkening. In practice, measured against the float-density
// path at ink 0.10, that floor sits under a single grey level and the two renders are
// indistinguishable. The density path is kept for its structural guarantees, not
// because this one looks wrong.

// The ink colour is tinted here and the paper comes from the swapchain clear, which
// VkContext::beginSwapchainPass interpolates from the same two ends at the same tint
// -- so this path and the density path agree at every tint, not just at 0 and 1.

layout(push_constant) uniform Push
{
    mat4 viewProj;
    float alpha;
    float ink;
    float tint; // 0 = black ink on white, 1 = full ink on paper
} pc;

// MIRRORED from palette.h. Change one, change all three (see tonemap.frag).
const vec3 kInk = vec3(0.1020, 0.0824, 0.0706); // #1A1512

layout(location = 0) out vec4 outColor;

void main()
{
    // Only the colour is tinted, never the alpha: alpha is 1 - exp(-ink), which is
    // what makes this path Beer-Lambert, and it is not a free parameter.
    outColor = vec4(mix(vec3(0.0), kInk, pc.tint), pc.alpha);
}
