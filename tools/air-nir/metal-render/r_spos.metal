// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Programmable sample positions (round 19): rsp_fs reads the pass's sample positions (setSamplePositions:count:, 4
// samples) with get_sample_position, by a literal index, by an index from a buffer and past the eight-position payload
// (which reads 0, as the translator reads it). Both roads read them from the fragment's push range at 96.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; };
struct FOut { float4 a [[color(0)]]; float4 b [[color(1)]]; };
vertex VOut rsp_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]]) { VOut o; o.pos = float4(p[vid], 0, 1); return o; }
fragment FOut rsp_fs(VOut in [[stage_in]], constant uint &k [[buffer(0)]])
{
   FOut o;
   o.a = float4(get_sample_position(0), get_sample_position(1));
   o.b = float4(get_sample_position(k), get_sample_position(k + 9u));
   return o;
}
