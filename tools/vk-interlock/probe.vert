#version 450
// tools/vk-interlock: every primitive covers the whole target (mode bits 3 and 4 clear), exactly one pixel centre of its
// own (bit 3: primitive i the pixel (i % w, i / w)), or (bit 4, plan-2) is one of two triangles of rectangle i / 2 of the
// rects buffer (x0, y0, x1, y1 in pixels; corners on pixel edges cover pixel centres exactly); prim is then the
// rectangle's index.
layout(push_constant) uniform PC { uint mode; uint n; uint w; uint h; } pc;
layout(set = 0, binding = 2, std430) readonly buffer R { vec4 rect[]; } rects;
layout(location = 0) flat out uint prim;
void main()
{
    uint i = uint(gl_VertexIndex) / 3u, c = uint(gl_VertexIndex) % 3u;
    prim = i;
    vec2 p;
    if ((pc.mode & 16u) != 0u) {
        uint r = uint(gl_VertexIndex) / 6u, k = uint(gl_VertexIndex) % 6u;
        vec4 q = rects.rect[r];
        vec2 cs[6] = vec2[6](q.xy, q.zy, q.xw, q.zy, q.zw, q.xw);
        prim = r;
        p = cs[k] / vec2(float(pc.w), float(pc.h)) * 2.0 - 1.0;
    } else if ((pc.mode & 8u) != 0u) {
        vec2 o = vec2(float(i % pc.w), float(i / pc.w));
        vec2 d = c == 0u ? vec2(0.0) : c == 1u ? vec2(1.5, 0.0) : vec2(0.0, 1.5);
        p = (o + d) / vec2(float(pc.w), float(pc.h)) * 2.0 - 1.0;
    } else {
        p = c == 0u ? vec2(-1.0, -1.0) : c == 1u ? vec2(3.0, -1.0) : vec2(-1.0, 3.0);
    }
    gl_Position = vec4(p, 0.0, 1.0);
}
