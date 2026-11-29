// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 17, part 8 of the kept-buffer port (nvk_air_to_nir.c air_k16_privatize): `if (a && b) X else Y`, Y shared by the
// two tests (the inner test's arm is a block it does not dominate). structured_plan privatizes the deep shared
// continuation first (privatize_deep_shared_continuations: Y cloned for the inner test, its merge's phi taking the
// clone's value), then plans it with every phi an OpPhi: the translator's wrapper keeps no descriptor of the constant
// buffer read at a self loop's counter in X (the second test reads a device buffer at a row of [[position]], which
// Apple's compiler does not hoist), and with part 8 the road says so itself.
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk17e_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
fragment float4 rk17e_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], device const float *d [[buffer(1)]])
{
   float4 acc;
   if (in.uv.x > 0.0f && d[uint(in.pos.y) & 7u] > 0.5f) {
      acc = w[7];
#pragma clang loop unroll(disable)
      for (int i = 0; i < 3; i++)
         acc = acc * 0.5f + w[i];
   } else {
      acc = w[6] * 0.25f + float4(in.uv, 0.0f, 1.0f);
   }
   return acc;
}
