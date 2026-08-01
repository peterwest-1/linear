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

layout(push_constant) uniform Push
{
    mat4 viewProj;
    float alpha;
} pc;

layout(location = 0) out vec4 outColor;

void main()
{
    outColor = vec4(0.0, 0.0, 0.0, pc.alpha);
}
