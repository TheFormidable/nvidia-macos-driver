// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// fetch_direct_test.m's functions: framebuffer fetch ([[color(n)]]) read and blended by hand, the shapes of Core
// Animation's in-place functions (one attachment read at the pixel), path_blit (three attachments, color(2) a coverage
// mask) and inplace_copy (the colour written to a texture, no colour output). Every value depends on the pixel, the draw's
// constant and the instance, so a read of anything but what the earlier draws (and instances) wrote shows.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; uint inst [[flat]]; };
// a rectangle (x0, y0, x1, y1 in NDC) as two triangles, once per instance
vertex VOut fd_vs(uint vid [[vertex_id]], uint iid [[instance_id]], constant float4 &r [[buffer(0)]])
{
   const float2 c[6] = { float2(r.x, r.y), float2(r.z, r.y), float2(r.x, r.w), float2(r.z, r.y), float2(r.z, r.w), float2(r.x, r.w) };
   VOut o; o.pos = float4(c[vid], 0, 1); o.inst = iid; return o;
}
// k.xy: 1 / the target's size; k.z: the draw's blue; k.w: the step per instance
static float4 fd_src(VOut in, float4 k) { return float4(in.pos.x * k.x, in.pos.y * k.y, k.z + float(in.inst) * k.w, 1); }

// does not read: a constant colour (the draws before and after the reading ones)
fragment float4 fd_fill4(VOut in [[stage_in]], constant float4 &k [[buffer(0)]]) { return k; }
fragment float fd_fill1(VOut in [[stage_in]], constant float4 &k [[buffer(0)]]) { return k.x; }
// reads colour 0 as half4 (WindowServer's _lph functions), BGRA8 and RGBA16F targets
fragment half4 fd_read4(VOut in [[stage_in]], half4 dst [[color(0)]], constant float4 &k [[buffer(0)]])
{
   return dst * 0.5h + half4(fd_src(in, k)) * 0.5h;
}
// reads colour 0 as float4 (the _lpf functions)
fragment float4 fd_read4f(VOut in [[stage_in]], float4 dst [[color(0)]], constant float4 &k [[buffer(0)]])
{
   return dst * 0.5 + fd_src(in, k) * 0.5;
}
// the mask formats: one channel
fragment half fd_read1h(VOut in [[stage_in]], half m [[color(0)]], constant float4 &k [[buffer(0)]])
{
   return m * 0.5h + half(fd_src(in, k).x) * 0.25h + half(k.z + float(in.inst) * k.w);
}
fragment float fd_read1f(VOut in [[stage_in]], float m [[color(0)]], constant float4 &k [[buffer(0)]])
{
   return m * 0.5 + fd_src(in, k).x * 0.25 + k.z + float(in.inst) * k.w;
}
// two attachments (a linear and a tiled one): reads colour 0, writes both
struct F2 { half4 c0 [[color(0)]]; half4 c1 [[color(1)]]; };
fragment F2 fd_read2(VOut in [[stage_in]], half4 d0 [[color(0)]], constant float4 &k [[buffer(0)]])
{
   F2 o; const half4 s = half4(fd_src(in, k));
   o.c0 = d0 * 0.5h + s * 0.5h; o.c1 = d0.bgra * 0.75h + s * 0.25h; return o;
}
fragment F2 fd_fill2(VOut in [[stage_in]], constant float4 &k [[buffer(0)]]) { F2 o; o.c0 = half4(k); o.c1 = half4(k.wzyx); return o; }
// path_blit's shape: two colours and a float mask; reads the mask (color(2)) only, accumulates coverage into it
struct F3 { half4 c0 [[color(0)]]; half4 c1 [[color(1)]]; half m [[color(2)]]; };
fragment F3 fd_pathblit(VOut in [[stage_in]], half mask [[color(2)]], constant float4 &k [[buffer(0)]])
{
   F3 o; const half cov = half(fd_src(in, k).x) * half(k.z);
   o.c0 = half4(mask, abs(mask - 1.0h), cov, 1.0h); o.c1 = half4(1.0h - mask, mask * 0.5h, 0.25h, 1.0h); o.m = mask + cov;
   return o;
}
fragment F3 fd_fill3(VOut in [[stage_in]], constant float4 &k [[buffer(0)]]) { F3 o; o.c0 = half4(k); o.c1 = half4(k.yxwz); o.m = half(k.w); return o; }
// inplace_copy's shape: colour 0 written to a texture at the pixel, no colour output
fragment void fd_inplace(VOut in [[stage_in]], half4 dst [[color(0)]], texture2d<half, access::write> t [[texture(0)]])
{
   t.write(dst, uint2(in.pos.xy));
}
// colour 1 read in a pass that has only colour 0 (Core Animation's fragments read color(0..2) in one-attachment passes):
// the dummy image, zeros
fragment half4 fd_noatt(VOut in [[stage_in]], half4 d0 [[color(0)]], half4 d1 [[color(1)]], constant float4 &k [[buffer(0)]])
{
   return d0 * 0.5h + half4(fd_src(in, k)) * 0.5h + d1 * 100.0h;
}
