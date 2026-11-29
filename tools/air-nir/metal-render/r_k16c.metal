// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 16, part 3 of the kept-buffer port (nvk_air_to_nir.c air_k16_cfg's do-while loops): a constant buffer read in
// two nested loops, kept loops (unroll disabled), at an index of both counters. Apple's compiler makes the outer loop a
// do-while of three blocks (its header, the inner loop, its latch) and the inner one a self loop whose exit is that latch,
// as SceneKit's post-tessellation vertex functions are. The frontend's pre-pass asks about the buffer (phis); the
// translator's structured plan keeps both counters OpPhi (the inner loop's merge split off its latch), so its wrapper
// keeps no descriptor, and with part 3 the road says so itself.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; };
vertex VOut rk16c_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   return o;
}
fragment float4 rk16c_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   float4 acc = 0;
   float tmp[4];
#pragma clang loop unroll(disable)
   for (int i = 0; i < 4; i++) {
      float4 row = 0;
#pragma clang loop unroll(disable)
      for (int j = 0; j < 4; j++)
         row += w[i * 4 + j] * float(j + 1);
      tmp[i] = row.x;
      acc += row * float(i + 1);
   }
   return acc + float4(tmp[0], tmp[1], tmp[2], tmp[3]) * 0.0625f;
}
