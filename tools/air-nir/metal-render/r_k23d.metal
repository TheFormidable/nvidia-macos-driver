// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 23 (kept-buffer port, piece 4): RenderBox's path vertex stages, as a fragment. A buffer of segments the helper
// (not inlined by Apple's compiler) reads both as segments and as float2 pairs, which makes it raw for the translator
// (two GEP source types), and searches through a pointer phi and its select recurrence (raw_only_induction_phi); the
// reading is picked by a bit of a state a function constant gives (prune_constant_cfg drops the other once the helper
// is spliced). With the state's bit clear the search survives and its middle's offset is data: the translator keeps
// the segments, and with round 23's piece 4 the road decides the same and reads them through their descriptor (no
// SPIR-V made).
#include <metal_stdlib>
using namespace metal;
constant uint rk23d_state [[function_constant(0)]];
struct Seg { int count; float recip_n; packed_float2 p1; packed_float2 p2; packed_float2 p3; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk23d_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = float2(p[vid].x * 0.5 + 0.5, 0.5 - p[vid].y * 0.5);
   return o;
}
__attribute__((noinline)) static float2 rk23d_search(uint state, device const Seg *s, int key, float2 uv)
{
   if (state & 64u) {
      device const float2 *f = (device const float2 *)s;
      const int j = int(uv.x * 4.0);
      return f[j + 1] + f[j + 2];
   }
   if (s->count <= key)
      return float2(0);
   int n = s[0].count;
   device const Seg *p = s + 1;
   while (n > 1) {
      const int half_n = n >> 1;
      device const Seg *q = p + half_n;
      const bool left = q->count > key;
      p = left ? p : q;
      n = left ? half_n : n - half_n;
   }
   return float2(p->p1) + float2(p[-1].p3) * p->recip_n;
}
fragment float4 rk23d_fs(VOut in [[stage_in]], constant uint4 *w [[buffer(0)]], device const Seg *segs [[buffer(1)]])
{
   return float4(rk23d_search(rk23d_state, segs, int(w[0].x & 255u), in.uv), 0, 1);
}
