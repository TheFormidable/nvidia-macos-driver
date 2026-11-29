// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 17, part 7 of the kept-buffer port (nvk_air_to_nir.c air_k16_cfg: a loop entered from a conditional branch):
// loops of a run-time count, so Apple's compiler guards each (the guard's arm is the loop's header, its other arm the
// loop's exit, which forest_loop_merges splits): one in the entry, one in a helper with branches, as RenderBox's path
// helpers walk their segments. A constant buffer read at the counters: the translator keeps no descriptor, and with part
// 7 the road says so itself.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk17c_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk17c_walk(float4 c, int n)
{
   float4 r = c;
#pragma clang loop unroll(disable)
   for (int i = 0; i < n; i++)
      r = r * 0.5f + float4(float(i), 0.25f, 0.0f, 0.125f);
   return r;
}
fragment float4 rk17c_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   const int n = int(in.uv.x * 4.0f + 4.0f);
   float4 acc = 0;
#pragma clang loop unroll(disable)
   for (int i = 0; i < n; i++)
      acc += w[i];
   return rk17c_walk(acc, int(in.uv.y * 2.0f + 2.0f));
}
