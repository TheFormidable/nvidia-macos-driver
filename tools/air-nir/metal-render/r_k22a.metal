// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 22 (kept-buffer port, piece 1): a helper whose switch covers every value of its selector, so Apple's compiler
// gives the switch a default block of `unreachable` alone (as RenderBox's Gradient::fold_value, value, color and
// primitive_shape do). The translator plans it as any switch (its merge past the dead default, the default an
// OpUnreachable); the road reads that plan itself and decides the constant buffer.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk22a_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk22a_mode(uint m, float4 a)
{
   float4 r;
   switch (m & 3u) {
   case 0: r = a * 0.5f; break;
   case 1: r = a + 0.25f; break;
   case 2: r = a - 0.125f; break;
   case 3: r = a * a; break;
   }
   return r;
}
fragment float4 rk22a_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   float4 acc = w[0];
#pragma clang loop unroll(disable)
   for (int i = 1; i < 4; i++)
      acc += w[i];
   return rk22a_mode(as_type<uint>(w[0].w), acc);
}
