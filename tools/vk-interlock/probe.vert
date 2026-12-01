#version 450
// tools/vk-interlock: every primitive covers the whole target (mode bit 3 clear) or exactly one pixel centre of its own
// (bit 3 set: primitive i the pixel (i % w, i / w)).
layout(push_constant) uniform PC { uint mode; uint n; uint w; uint h; } pc;
layout(location = 0) flat out uint prim;
void main()
{
    uint i = uint(gl_VertexIndex) / 3u, c = uint(gl_VertexIndex) % 3u;
    prim = i;
    vec2 p;
    if ((pc.mode & 8u) != 0u) {
        vec2 o = vec2(float(i % pc.w), float(i / pc.w));
        vec2 d = c == 0u ? vec2(0.0) : c == 1u ? vec2(1.5, 0.0) : vec2(0.0, 1.5);
        p = (o + d) / vec2(float(pc.w), float(pc.h)) * 2.0 - 1.0;
    } else {
        p = c == 0u ? vec2(-1.0, -1.0) : c == 1u ? vec2(3.0, -1.0) : vec2(-1.0, 3.0);
    }
    gl_Position = vec4(p, 0.0, 1.0);
}
