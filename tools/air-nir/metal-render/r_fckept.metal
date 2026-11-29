// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// round 14: a fragment function made with function constants that indexes a buffer with a value read from memory (a
// buffer the translator keeps a bounds-checked descriptor): its palette read past its end gives 0. The kept-buffer
// warm-up test (kept-warm-run.sh) makes it with two constant sets.
#include <metal_stdlib>
using namespace metal;
constant float fck_scale [[function_constant(0)]];
struct VOut { float4 pos [[position]]; };
vertex VOut fck_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]]) { VOut o; o.pos = float4(p[vid], 0, 1); return o; }
fragment float4 fck_fs(VOut in [[stage_in]], device const uint *idx [[buffer(0)]], device const float *pal [[buffer(1)]])
{
   const uint p = uint(in.pos.x) + uint(in.pos.y) * 64;
   const uint k = idx[p];
   return float4(pal[k] * fck_scale, float(k), fck_scale, 1);
}
