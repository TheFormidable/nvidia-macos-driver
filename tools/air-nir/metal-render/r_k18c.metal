// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 18, part 2 of the kept-buffer port (nvk_air_to_nir.c air_k16_part1's calls): a device buffer passed, as the
// entry's argument itself, to a helper with branches and a loop (not inlined by Apple's compiler), as RenderBox's
// stroke and path stages pass theirs. The emitter passes it as the descriptor's pointer (a parameter is never one of its
// unmodeled pointers, so no byte cursor is refused and no call spliced), the helper's access chains are the buffer's,
// read at the loop's counter and a constant: its wrapper keeps no descriptor, and with part 2 the road says so itself.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk18c_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk18c_sum(device const float4 *s, float2 uv)
{
   float4 r = 0;
#pragma clang loop unroll(disable)
   for (int i = 0; i < 3; i++)
      r += s[i];
   if (uv.x > 0.25f)
      r = r * 0.5f + s[4];
   return r;
}
fragment float4 rk18c_fs(VOut in [[stage_in]], device const float4 *s [[buffer(0)]], constant float4 *w [[buffer(1)]])
{
   float4 acc = w[0];
   if (in.uv.y > 0.0f)
      acc += w[1];
   return acc + rk18c_sum(s, in.uv);
}
