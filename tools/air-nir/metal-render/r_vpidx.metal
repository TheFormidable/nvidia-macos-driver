// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: a fragment that reads [[viewport_array_index]] (the translator's flat ViewportIndex input). The plugin draws
// with one viewport (setViewports:count: keeps the first), so the vertex stage writes 0 there, worked out from its
// buffer, and the fragment writes what it reads beside its position
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; uint vp [[viewport_array_index]]; };
vertex VOut rvp_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0.5, 1);
   o.vp = p[vid].x > 2.0f ? 1u : 0u;
   return o;
}
fragment float4 rvp_fs(VOut in [[stage_in]])
{
   return float4(float(in.vp) + 0.25f, in.pos.x / 64.0f, 0.5f, 1.0f);
}
