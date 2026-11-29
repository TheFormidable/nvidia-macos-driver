// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 16, part 4 of the kept-buffer port (nvk_air_to_nir.c air_k16_cfg: loops in loops, selections in loops, merges
// selections share): a constant buffer read in an inner loop at an index of both counters, the inner loop's header a
// selection whose arms merge with a nested one's at the loop's latch, after three nested ifs that merge at one block, as
// SceneKit's 17-block post-tessellation vertex functions are. The frontend's pre-pass asks about the buffer (phis); the
// translator's structured plan keeps every phi an OpPhi (the shared merges each get their own block, the loop header's
// selection split off), so its wrapper keeps no descriptor, and with part 4 the road says so itself.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk16d_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
fragment float4 rk16d_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   float s = 0;
   if (in.uv.x > 0.0f) {
      s = 1;
      if (in.uv.y > 0.0f) {
         s = 2;
         if (in.uv.x > in.uv.y + 0.01f)
            s = 3;
      }
   }
   float4 acc = 0;
#pragma clang loop unroll(disable)
   for (int i = 0; i < 4; i++) {
#pragma clang loop unroll(disable)
      for (int j = 0; j < 4; j++) {
         float4 v = w[i * 4 + j];
         if (in.uv.x > 0.5f)
            v *= 2.0f;
         else if (in.uv.y > 0.5f)
            v *= 3.0f;
         acc += v;
      }
      acc *= 0.5f;
   }
   return acc + s;
}
