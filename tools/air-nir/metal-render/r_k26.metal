// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 26 (the experimental mode: a function without an oracle). A resource shape we wrote ourselves after the one a
// text-rendering fragment in the AIR cache has: a grid of cells in a device int buffer (its width and height, then
// each cell's offset of its list in the same buffer), each list a count and then indices into a device buffer of
// segments. The pointer to the pixel's list is the list itself when the pixel's cell is inside the grid and null
// otherwise (a phi of a pointer into the grid and null), compared with null in the entry and again in a helper Apple's
// compiler does not inline, which walks the list and reads the segments it names. The translator keeps the grid a
// storage-buffer descriptor (its index is data) and errs on the null ("logical null buffer pointer requires explicit
// lowering"): there is no module to judge the frontend by, so a release plugin makes no pipeline of it on either road;
// a development plugin with NVMTL_AIR_NIR_NO_ORACLE=1 makes it on the road, every buffer read at its address (Metal's
// contract), checked without an oracle, and the draw is compared with the CPU's (render_tests.h r_k26).
#include <metal_stdlib>
using namespace metal;
struct Seg { float4 color; float2 center; float radius; float weight; };
struct Uni { float2 cells; float2 bias; float4 tint; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk26_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid] * 0.5 + 0.5;
   return o;
}
__attribute__((noinline)) static float4
rk26_shade(device const int *list, device const Seg *segs, constant Uni &u)
{
   if (list == nullptr)
      return float4(1, 0, 1, 1);   // not reached: the entry tests first, as the cache's fragment does
   const int n = list[0];
   float4 acc = 0;
   for (int i = 1; i <= n; i++) {
      device const Seg &s = segs[list[i]];
      acc += s.color * s.weight;
      acc.xy += s.center * s.radius;
   }
   return acc * u.tint;
}
fragment float4 rk26_fs(VOut in [[stage_in]], constant Uni &u [[buffer(0)]], device const Seg *segs [[buffer(1)]],
                        device const int *grid [[buffer(2)]])
{
   const int2 c = int2(floor(in.uv * u.cells + u.bias));
   const int w = grid[0], h = grid[1];
   device const int *list = nullptr;
   if (c.x >= 0 && c.y >= 0 && c.x < w && c.y < h)
      list = grid + grid[2 + c.x + c.y * w];
   if (list == nullptr || list[0] == 0)
      return float4(0, 0, 0, 0.5);
   return rk26_shade(list, segs, u);
}
// r_k26_text: a vertex stage of ours for a text-rendering fragment of the system's that reads a [[user(texturecoord)]]
// float2 (its library comes from PLUGIN_RUN_EXTRA_AIR, as sa_text.metallib: nothing of it is in the tree); the fragment
// is drawn with a grid that leaves every pixel's pointer null or its list empty, where it returns 0
struct TOut { float4 pos [[position]]; float2 texcoord [[user(texturecoord)]]; };
vertex TOut rk26_textvs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   TOut o;
   o.pos = float4(p[vid], 0, 1);
   o.texcoord = p[vid] * 0.5 + 0.5;
   return o;
}
