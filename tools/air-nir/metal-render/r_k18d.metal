// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 18, part 2 of the kept-buffer port (nvk_air_to_nir.c air_dd_before_passes' parameters that alias a buffer): a
// device buffer and an index buffer passed, as the entry's arguments themselves, to a helper with branches (not inlined
// by Apple's compiler) that reads the first at indices it loads from the second. The emitter passes the descriptors'
// pointers and inline_all_emitted_helpers splices the helper: the access chain of the first is indexed with data, so its
// wrapper keeps that buffer a descriptor (and not the others), and with part 2 the road says so itself.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk18d_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk18d_pick(device const float4 *s, device const uint *ix, float2 uv)
{
   float4 r = s[ix[0] & 7u];
   if (uv.x > 0.25f)
      r += s[ix[1] & 7u];
   return r;
}
fragment float4 rk18d_fs(VOut in [[stage_in]], device const float4 *s [[buffer(0)]], device const uint *ix [[buffer(1)]],
                         constant float4 *w [[buffer(2)]])
{
   float4 acc = w[0];
   if (in.uv.y > 0.0f)
      acc += w[1];
   return acc + rk18d_pick(s, ix, in.uv);
}
