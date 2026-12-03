// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 23 (kept-buffer port, piece 5a): CoreAnimation's fixed_frag_lpf_cpf arguments, as a point draw. Its
// [[point_coord]] exists only under a function constant gate the static initializer computes through branches (a phi:
// CA's has_point_coord), to which the translator's static_init_int_global_values gives no value: meta's
// present_system_value_role then drops the argument, and stage_input binds it to const_zero, an OpUndef: the translator's
// module reads an undefined point coordinate whatever the gate's value at run time (the constants here make it true;
// NVK renders NaN). The road read the real one; with piece 5a it binds the argument as the translator does (an undef),
// and the two roads write the same bytes. Beside it, two device buffers: d at an index from a varying (not kept) and e at an
// index loaded from the constant buffer (kept), which with piece 5a the road decides (no SPIR-V made).
#include <metal_stdlib>
using namespace metal;
constant bool rk23e_a [[function_constant(0)]];
constant uchar rk23e_n0 [[function_constant(1)]];
constant uchar rk23e_n1 [[function_constant(2)]];
constant uchar rk23e_n2 [[function_constant(3)]];
constant bool rk23e_gate = rk23e_a || (rk23e_n0 < 3 && uint(rk23e_n0) + uint(rk23e_n1) > 2u) || rk23e_n2 == 3;
struct VOut { float4 pos [[position]]; float size [[point_size]]; float2 uv; };
vertex VOut rk23e_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.size = 8;
   o.uv = float2(float(vid) * 0.25 + 0.0625, 0);
   return o;
}
fragment float4 rk23e_fs(VOut in [[stage_in]], float2 pc [[point_coord, function_constant(rk23e_gate)]],
                         constant uint4 *w [[buffer(0)]], device const float *d [[buffer(3)]],
                         device const float *e [[buffer(4)]])
{
   float4 acc = float4(d[uint(in.uv.x * 8.0) & 7u], e[w[0].x & 15u], 0.0, 1.0);
   if (rk23e_gate)
      acc.zw += pc;
   return acc;
}
