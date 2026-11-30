// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21: vft_tex's table functions, of uber_fragment 867b's custom-effect signature (every result exact in half)
#include <metal_stdlib>
using namespace metal;
struct XArgs { float4 tint; uint mode; };

[[visible]] half4 rbx_tint(texture2d<half> t0, texture2d<half> t1, texture2d<half> t2, float2 pos, half4 color,
                           device const uchar *args, device const uchar *extra)
{
   const device XArgs *a = (const device XArgs *)args;
   return color * half4(a->tint);
}
[[visible]] half4 rbx_read(texture2d<half> t0, texture2d<half> t1, texture2d<half> t2, float2 pos, half4 color,
                           device const uchar *args, device const uchar *extra)
{
   const device XArgs *a = (const device XArgs *)args;
   const uint2 p = uint2(pos);
   const half4 r = a->mode == 0 ? t2.read(p) : a->mode == 1 ? t1.read(p) : color;
   const device half4 *e = (const device half4 *)extra;
   return r + e[p.x & 3u];
}
[[visible]] half4 rbx_mix(texture2d<half> t0, texture2d<half> t1, texture2d<half> t2, float2 pos, half4 color,
                          device const uchar *args, device const uchar *extra)
{
   const uint2 p = uint2(pos);
   return t0.read(p) * color + t1.read(p);
}
