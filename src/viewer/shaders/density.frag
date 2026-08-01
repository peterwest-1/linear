#version 450

// Writes raw optical density, to be accumulated by ADDITIVE blending into a float
// attachment. The result is literally Optimizer::ink_ computed on the GPU:
// depositLine() adds `ink` along the segment, and so does this.
//
// Addition commutes, so the result is order-independent by construction -- a
// stronger guarantee than the alpha-blend path's "depth writes off, so draw order
// happens not to matter". No 8-bit floor either: the attachment is float, so dark
// regions keep darkening all the way down instead of stalling around 10/255.

layout(push_constant) uniform Push
{
    mat4 viewProj;
    float alpha;
    float ink;
} pc;

layout(location = 0) out vec4 outDensity;

void main()
{
    outDensity = vec4(pc.ink, 0.0, 0.0, 0.0);
}
