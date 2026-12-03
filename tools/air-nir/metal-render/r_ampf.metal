// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21: round 19's note on multiview: "a fragment's add of a constant to a value derived from the view index lost
// its fraction". A pipeline amplified into 2 views; the fragment adds constants with a fraction to the view index it
// reads itself and to one the vertex stage passed (flat and interpolated), every result exact.
#include <metal_stdlib>
using namespace metal;
struct FOut { float4 pos [[position]]; float vi; uint fvi [[flat]]; };
vertex FOut rampf_vs(uint vid [[vertex_id]], ushort aid [[amplification_id]], constant float2 *p [[buffer(0)]])
{
   FOut o;
   o.pos = float4(p[vid], 0, 1);
   o.vi = float(aid);
   o.fvi = uint(aid);
   return o;
}
fragment float4 rampf_fs(FOut in [[stage_in]], ushort aid [[amplification_id]])
{
   return float4(float(aid) + 0.125f, in.vi + 0.25f, float(in.fvi) * 0.5f + 0.375f, float(aid) * 0.75f - 0.0625f);
}
