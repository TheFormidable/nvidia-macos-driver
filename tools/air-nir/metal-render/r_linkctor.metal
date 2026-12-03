// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// round 15: a fragment whose module runs a static initializer (program-scope constants computed from a function
// constant) calling a visible function linked at pipeline creation whose module runs one of its own: the linked text
// gives @llvm.global_ctors twice, differently (as RenderBox's custom_effect_fragment and the effects linked into it do),
// and both static initializers must run
#include <metal_stdlib>
using namespace metal;
constant uint rlc_n [[function_constant(0)]];
constant float rlc_scale = float(rlc_n) * 0.125f;
constant bool rlc_odd = (rlc_n & 1u) != 0;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rlc_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1); o.uv = float2(p[vid].x * 0.5 + 0.5, 0.5 - p[vid].y * 0.5);
   return o;
}
[[visible]] float4 rlc_fx(float2 uv);
fragment float4 rlc_fs(VOut in [[stage_in]])
{
   const float4 own = float4(in.uv * rlc_scale, rlc_odd ? 0.75f : 0.25f, 1);
   return own + rlc_fx(in.uv);
}
