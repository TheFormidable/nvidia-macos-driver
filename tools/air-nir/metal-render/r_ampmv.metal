// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 19: [[amplification_id]] and [[amplification_count]] in a pipeline amplified into 2 views (multiview,
// NVMTL_VERTEX_AMPLIFICATION=1): view v's quad moved right by v / 4 in clip space, the id and count to a varying, the
// fragment's own id and the count in its colour (no fragment add of a constant to an id-derived value: NVK loses its
// fraction under multiview on both roads, round 19's notes)
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 ac; };
vertex VOut rampmv_vs(uint vid [[vertex_id]], ushort aid [[amplification_id]], ushort acount [[amplification_count]],
                      constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid].x + float(aid) * 0.25f, p[vid].y, 0, 1);
   o.ac = float2(float(aid) * 0.5f + 0.25f, float(acount));
   return o;
}
fragment float4 rampmv_fs(VOut in [[stage_in]], ushort aid [[amplification_id]], ushort acount [[amplification_count]])
{
   return float4(in.ac.x, in.ac.y * 0.5f, float(aid) * 2.0f, float(acount) * 0.75f);
}
