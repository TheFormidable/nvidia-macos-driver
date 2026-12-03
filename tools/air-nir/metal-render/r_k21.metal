// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21 (kept-buffer port, part C1): a buffer argument its function constant disables, still read in code the
// constants do not fold (as RenderBox's gradients read their tables and stops): through a helper, an element GEP, a
// select of two of them and loads. The translator binds it ZeroPointer (a Private zero variable), so its reads are
// constants and it is no root the wrapper keeps; the road follows those uses and decides w itself (not kept).
#include <metal_stdlib>
using namespace metal;
constant bool rk21_tables [[function_constant(0)]];
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk21_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk21_lookup(device const float4 *t, uint i, bool hi)
{
   device const float4 *a = t + 1;
   device const float4 *b = t + 2;
   device const float4 *s = hi ? a : b;
   return s[i & 3u];
}
fragment float4 rk21_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]],
                        device const float4 *tables [[buffer(1), function_constant(rk21_tables)]])
{
   float4 acc = w[0];
#pragma clang loop unroll(disable)
   for (int i = 1; i < 4; i++)
      acc += w[i];
   if (in.uv.x > 4.0f)   /* never on the quad: the disabled buffer's reads stay in code the constants do not fold */
      acc += rk21_lookup(tables, uint(in.uv.y * 8.0f), in.uv.y > 0.0f);
   return acc;
}
