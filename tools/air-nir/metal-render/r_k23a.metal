// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 23 (kept-buffer port, piece 1): RenderBox's Gradient::color_out shape. A structure of two fixed arrays of
// halves (RenderBox's Tables: one transfer function each) passed to a helper that picks one array by a run-time mode (a
// select of two pointers) and reads it at an index computed from data. The translator types the buffer's block as the
// structure itself (stage_input/mod.rs BufWrap::Direct: no runtime array), so its wrapper never keeps it, whatever
// indexes it; with round 23's piece 1 the road types the block the same way and decides it (no SPIR-V made).
#include <metal_stdlib>
using namespace metal;
struct Tables { half a[64]; half b[64]; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk23a_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static half rk23a_out(uint m, device const Tables *t, uint ix)
{
   device const half *arr = (m & 1u) ? t->b : t->a;
   return arr[ix];
}
fragment float4 rk23a_fs(VOut in [[stage_in]], constant uint4 *w [[buffer(0)]], device const Tables *t [[buffer(4)]])
{
   const uint ix = w[0].x & 63u;
   return float4(float(rk23a_out(w[0].y, t, ix)), float(rk23a_out(w[0].y + 1u, t, (ix + 1u) & 63u)), float(ix), 1.0);
}
