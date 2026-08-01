#version 450

// Segments arrive already normalised to model space by NormalizeTransform, so all
// this has to do is apply the orbit camera.

layout(push_constant) uniform Push
{
    mat4 viewProj;
    float alpha;
} pc;

layout(location = 0) in vec3 inPos;

void main()
{
    gl_Position = pc.viewProj * vec4(inPos, 1.0);
}
