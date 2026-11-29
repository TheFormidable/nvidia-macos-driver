// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 16, part 2 of the kept-buffer port (nvk_air_to_nir.c air_k16_cfg): two buffers the translator's module keeps no
// descriptor for, in a fragment with a self loop and a selection, decided by the road without that module. The constant
// block is read at an index of the loop's counter (a phi: the frontend's pre-pass asks about it; the translator's
// structured plan keeps it an OpPhi, which its wrapper follows to 0 and an add), and a device byte buffer inside an if at
// an index of [[position]] (asked: a conversion; the translator's index reaches FragCoord's load only). The loop is kept a
// loop (unroll disabled), its exit the if's header, as VFX's bloom_blur fragments and RenderBox's mask fragments are.
#include <metal_stdlib>
using namespace metal;
struct K16U { float4 w[8]; };
struct VOut { float4 pos [[position]]; };
vertex VOut rk16b_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   return o;
}
fragment float4 rk16b_fs(VOut in [[stage_in]], constant K16U &u [[buffer(0)]], device const uchar *bytes [[buffer(2)]])
{
   float4 acc = 0;
#pragma clang loop unroll(disable)
   for (int i = 0; i < 8; i++)
      acc += u.w[i] * float(i + 1);
   const float x = floor(in.pos.x), y = floor(in.pos.y);
   if (x < 32.0f)
      acc.x += float(bytes[int(x + y * 64.0f)]) / 255.0f;
   return acc;
}
