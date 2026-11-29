// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// round 15: a texture handle stored into a local structure beside an array a loop fills, the structure handed by
// reference to a helper that reads only the array (RenderBox's RB::Layer in displacementMap_v1 and distanceGradient_v1):
// once the helper is inlined the handle's store stays, into a local that the array's run-time index keeps in memory,
// and nothing reads the handle back; the texture is sampled through the argument. plugin-run.sh builds it at -O1 with
// the member stored as RenderBox's AIR stores it (a pointer store: this Metal compiler copies it as an integer)
#include <metal_stdlib>
using namespace metal;
struct RtlLayer { texture2d<float> t; float2 m[5]; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rtl_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1); o.uv = float2(p[vid].x * 0.5 + 0.5, 0.5 - p[vid].y * 0.5);
   return o;
}
__attribute__((noinline)) static float2 rtl_coords(thread const RtlLayer &l, float2 uv)
{
   return clamp(uv * l.m[0] + l.m[1] * 0.125f, l.m[3] * 0.05f, l.m[4] * 0.24f);
}
fragment float4 rtl_fs(VOut in [[stage_in]], texture2d<float> tex [[texture(0)]], constant float *k [[buffer(0)]])
{
   RtlLayer l;
   l.t = tex;
   const float2 k01 = float2(k[0], k[1]);
   #pragma clang loop unroll(disable)
   for (int i = 0; i < 5; i++)
      l.m[i] = k01 * float(i + 1);
   constexpr sampler s(filter::nearest, address::clamp_to_edge);
   return tex.sample(s, rtl_coords(l, in.uv)) + float4(l.m[2] * 0.1f, 0, 0);
}
