// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 17, part 5 of the kept-buffer port (nvk_air_to_nir.c air_k16_graph, air_k16_part1's constant buffers): SceneKit's
// 37-block post-tessellation shape. A switch whose default is its own block (kept, an OpSwitch) chooses a stride; a switch
// without a default (its default is its merge: every switch is lowered, this one to a ladder of branches) reads a
// constant buffer in a self loop in one case, in a self loop that exits into another self loop in another; then, inside
// an if, a self loop exits into the if's merge, which has a phi (forest_loop_merges splits a block in front of it). That
// loop reads an index buffer at its counter plus the stride (not kept) and a float buffer at twice the index it read
// (kept: the translator's wrapper keeps it a bounds-checked descriptor), some indices past its end (0 on both roads).
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk17_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
fragment float4 rk17_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], constant int *ix [[buffer(1)]],
                        constant float *d [[buffer(2)]])
{
   const int q = int(in.uv.x * 2.0f + 2.0f);
   int k;
   switch (q) {
   case 1: k = 4; break;
   case 2: k = 16; break;
   case 3: k = 20; break;
   default: k = 0; break;
   }
   float4 acc = 0;
   switch (q) {
   case 1:
      acc += w[1];
      break;
   case 2:
      acc = w[7] * 0.25f;
#pragma clang loop unroll(disable)
      for (int i = 0; i < 3; i++)
         acc += w[i + 2];
      break;
   case 3:
      acc = w[7];
#pragma clang loop unroll(disable)
      for (int i = 0; i < 2; i++)
         acc += w[i + 5];
#pragma clang loop unroll(disable)
      for (int j = 0; j < 3; j++)
         acc = acc * 0.5f + w[j];
      break;
   }
   float2 t = 0;
   if (in.uv.y > -0.5f) {
      t = float2(w[7].z, 0.0f);
#pragma clang loop unroll(disable)
      for (int i = 0; i < 4; i++) {
         const int at = ix[i + k];
         t += float2(d[at * 2], d[at * 2 + 1]);
      }
   }
   return acc + float4(t, float(k), 1);
}
