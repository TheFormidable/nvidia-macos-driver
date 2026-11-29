// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 18 (nvk_air_to_nir.c air_k18_uop): air.is_function_constant_defined of a constant the request does not give,
// beside one it gives. The translator's specialization leaves that call a call (a value: its branch stays conditional
// when it plans) and makes a given one's `icmp eq i32 0, 0`, which the fold substitutes; the frontend's own
// specialization has replaced both with their value. The view reads each use as the translator's text has it: its
// wrapper keeps no descriptor of w, and the road says so itself.
#include <metal_stdlib>
using namespace metal;
constant bool rk18f_on [[function_constant(0)]];
constant int rk18f_opt [[function_constant(1)]];
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk18f_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
fragment float4 rk18f_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   float4 acc = w[0];
   if (!is_function_constant_defined(rk18f_opt)) {
#pragma clang loop unroll(disable)
      for (int i = 0; i < 2; i++)
         acc += w[i + 4];
   }
   if (rk18f_on)
      acc += w[1];
   return acc;
}
