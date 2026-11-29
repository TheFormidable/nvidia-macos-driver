// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 17, part 6 of the kept-buffer port (nvk_air_to_nir.c air_k16_part1's helpers with branches): a helper with
// branches and a loop (not inlined by Apple's compiler), called from a block ending in a branch, as RenderBox's blend
// helpers are; the entry reads a constant buffer at a self loop's counter. The translator plans the helper as it plans
// the entry, splices it at the call (inline_multiblock), its phis OpPhi: its wrapper keeps no descriptor, and with part 6
// the road says so itself.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk17b_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk17b_shade(float4 c, float2 uv)
{
   float4 r = c;
   if (uv.x > 0.25f) {
      r = r * 0.5f;
      if (uv.y > 0.25f)
         r += 0.25f;
   }
#pragma clang loop unroll(disable)
   for (int i = 0; i < 3; i++)
      r = r * 0.5f + float4(uv, 0.0f, 0.125f);
   return r;
}
fragment float4 rk17b_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   float4 acc = 0;
#pragma clang loop unroll(disable)
   for (int i = 0; i < 4; i++)
      acc += w[i];
   return rk17b_shade(acc, in.uv);
}
