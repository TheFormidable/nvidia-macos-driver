// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 24 (kept buffers by the frontend's own analysis): two fragments with a [[front_facing]] argument, which the
// ported kept rules do not cover (round 23's census: "an argument kind not ported (air.front_facing"), so an NVK before
// this round asks the translator's module (the descriptor retry: SPIR-V made). rk24a_fs reads RenderBox-like Tables (a
// structure of two fixed arrays) at an index from data: the translator never keeps such a block (no runtime array);
// the frontend keeps it now (its own analysis, "when in doubt, keep": debt, a bounds-checked descriptor), and the bytes
// stay the same. rk24b_fs reads a plain half pointer (a runtime array) there: both keep it.
#include <metal_stdlib>
using namespace metal;
struct Tables { half a[64]; half b[64]; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk24_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
fragment float4 rk24a_fs(VOut in [[stage_in]], bool front [[front_facing]], constant uint4 *w [[buffer(0)]],
                         device const Tables *t [[buffer(4)]])
{
   const uint ix = w[0].x & 63u;
   device const half *arr = (w[0].y & 1u) ? t->b : t->a;
   return float4(float(arr[ix]), float(t->a[(ix + 1u) & 63u]), float(ix), front ? 1.0 : 0.5);
}
fragment float4 rk24b_fs(VOut in [[stage_in]], bool front [[front_facing]], constant uint4 *w [[buffer(0)]],
                         device const half *t [[buffer(4)]])
{
   const uint ix = w[0].x & 63u;
   return float4(float(t[ix + 64u * (w[0].y & 1u)]), float(t[(ix + 1u) & 63u]), float(ix), front ? 1.0 : 0.5);
}
