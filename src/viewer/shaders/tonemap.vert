#version 450

// Fullscreen triangle, generated from gl_VertexIndex with no vertex buffer bound.
// One oversized triangle rather than two triangles: no seam down the diagonal, and
// nothing to allocate.

layout(location = 0) out vec2 outUV;

void main()
{
    outUV = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(outUV * 2.0 - 1.0, 0.0, 1.0);
}
