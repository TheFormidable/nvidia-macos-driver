// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31: a fragment that hands a buffer it never reads itself to a visible function linked at pipeline creation
// (fragmentLinkedFunctions), as RenderBox's custom effect fragments hand their custom_args to the effect: the linked
// effect (r_k31_fx) does not read it, and its module holds a local object with a texture stored in it (an alloca and a
// pointer store), so the translator's text inliner runs on the linked text but does not splice the effect (it is not
// internal). The buffer's reflected access is the question of round 24/25's inliner delta on a linked function; 3.0.53
// asked the translator for it, and called a null pointer when nothing had opened the translator's library yet.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk31l_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1); o.uv = float2(p[vid].x * 0.5 + 0.5, 0.5 - p[vid].y * 0.5);
   return o;
}
[[visible]] float4 rk31l_fx(texture2d<float> t, device const uchar *args, float2 uv);
fragment float4 rk31l_fs(VOut in [[stage_in]], texture2d<float> t [[texture(0)]], device const uchar *custom_args [[buffer(3)]])
{
   return rk31l_fx(t, custom_args, in.uv * 2 - 0.5);
}

// r_k31_choice: two textures handed to a linked effect (r_k31c_fx) that keeps both in a local array of layers and samples
// the one a run-time index picks (the frontend's choice of handles by the index, as the translator selects them)
[[visible]] float4 rk31c_fx(texture2d<float> a, texture2d<float> b, float2 uv, uint k);
fragment float4 rk31c_fs(VOut in [[stage_in]], texture2d<float> t0 [[texture(0)]], texture2d<float> t1 [[texture(1)]])
{
   return rk31c_fx(t0, t1, in.uv * 2 - 0.5, uint(in.pos.x) & 1u);
}
