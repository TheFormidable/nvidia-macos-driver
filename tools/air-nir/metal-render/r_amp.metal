// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: [[amplification_id]] and [[amplification_count]] in a pipeline that is not amplified, as the translator
// reads them (the count 1, the id 0): the vertex stage moves its triangle by the id and writes both to a varying, the
// fragment stage reads its own id and the count
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 ac; };
vertex VOut ramp_vs(uint vid [[vertex_id]], ushort aid [[amplification_id]], ushort acount [[amplification_count]],
                    constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid].x + float(aid) * 0.25f, p[vid].y, 0, 1);
   o.ac = float2(float(aid), float(acount));
   return o;
}
fragment float4 ramp_fs(VOut in [[stage_in]], ushort aid [[amplification_id]], ushort acount [[amplification_count]])
{
   return float4(in.ac.x + 0.25f, in.ac.y * 0.5f, float(aid) + 0.125f, float(acount) * 0.75f);
}
