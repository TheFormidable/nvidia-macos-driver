// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: a fragment that calls a visible function linked at pipeline creation (fragmentLinkedFunctions), drawn with
// argument samplers bound with pixel coordinates: the draw's pixel-sampler variant is made from the linked stages, as
// RenderBox's primitive_custom pipelines in iconservicesagent are (round 12's "no AIR at reflection"); on the road the
// variant's stages are the frontend's, with the samplers' state
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rlp_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1); o.uv = float2(p[vid].x * 0.5 + 0.5, 0.5 - p[vid].y * 0.5);
   return o;
}
[[visible]] float4 rlp_fx(texture2d<float> t, sampler s, float2 c);
struct FOut { float4 n [[color(0)]]; float4 l [[color(1)]]; };
fragment FOut rlp_fs(VOut in [[stage_in]], texture2d<float> t [[texture(0)]], sampler sn [[sampler(0)]], sampler sl [[sampler(1)]])
{
   FOut o;
   o.n = rlp_fx(t, sn, in.uv * 16); o.l = t.sample(sl, in.uv * 16);
   return o;
}
