// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 22 (kept-buffer port, piece 1): RenderBox's Gradient::value shape. A helper's switch covers every value of its
// selector (its default a block of `unreachable` alone); its cases leave through a block they share on the way to the
// return, and one case returns early past it. The translator's plan clones that shared block for each case but the last
// (privatize_switch_case_continuations) and gives the early case's selection a merge of its own; the road reads the same
// plan and decides the constant buffer.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk22b_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk22b_value(uint m, float4 a)
{
   float4 r;
   switch (m & 3u) {
   case 0: r = a * 0.5f; break;
   case 1: r = a + 0.25f; break;
   case 2:
      if (a.x > 100.0f)
         return float4(0.0f);
      r = a - 0.125f;
      break;
   case 3: r = a * a; break;
   }
   return r * 2.0f;
}
fragment float4 rk22b_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   float4 acc = w[0];
#pragma clang loop unroll(disable)
   for (int i = 1; i < 4; i++)
      acc += w[i];
   return rk22b_value(as_type<uint>(w[0].w), acc);
}
