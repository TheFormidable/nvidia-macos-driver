#version 450
// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/vk-interlock/win (round 24): the primitives of interlock_probe_win.c's runs. mode bits (push constant):
//   (none of 8, 16, 64, 128)  every primitive covers the whole target
//   8    primitive i covers the one pixel centre (i % w, i / w)
//   16   two triangles per rectangle i / 2 of the rects buffer (x0, y0, x1, y1 in pixels; prim is the rectangle's index)
//   64   the quad probe: primitive i covers one pixel, k = i % 4 of quad q = (i / 4) % (w * h / 4): (2 (q % (w/2)) + (k & 1),
//        2 (q / (w/2)) + (k >> 1)), so consecutive primitives touch different pixels of one quad
//   128  the tile probe: primitive i covers one pixel, j = i % (t * t) of tile g = (i / (t * t)) % tiles, t = pc.tile
layout(push_constant) uniform PC { uint mode; uint n; uint w; uint h; uint tile; } pc;
layout(set = 0, binding = 2, std430) readonly buffer R { vec4 rect[]; } rects;
layout(location = 0) flat out uint prim;
vec2 one_pixel(uint x, uint y, uint c)
{
    vec2 o = vec2(float(x), float(y));
    vec2 d = c == 0u ? vec2(0.0) : c == 1u ? vec2(1.5, 0.0) : vec2(0.0, 1.5);
    return (o + d) / vec2(float(pc.w), float(pc.h)) * 2.0 - 1.0;
}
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
    } else if ((pc.mode & 64u) != 0u) {
        uint qw = pc.w / 2u, q = (i / 4u) % (qw * (pc.h / 2u)), k = i % 4u;
        p = one_pixel(2u * (q % qw) + (k & 1u), 2u * (q / qw) + (k >> 1u), c);
    } else if ((pc.mode & 128u) != 0u) {
        uint t = pc.tile, tw = pc.w / t, g = (i / (t * t)) % (tw * (pc.h / t)), j = i % (t * t);
        p = one_pixel(t * (g % tw) + j % t, t * (g / tw) + j / t, c);
    } else if ((pc.mode & 8u) != 0u) {
        p = one_pixel(i % pc.w, i / pc.w, c);
    } else {
        p = c == 0u ? vec2(-1.0, -1.0) : c == 1u ? vec2(3.0, -1.0) : vec2(-1.0, 3.0);
    }
    gl_Position = vec4(p, 0.0, 1.0);
}
