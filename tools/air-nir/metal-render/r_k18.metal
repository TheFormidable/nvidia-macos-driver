// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 18, part 1 of the kept-buffer port (nvk_air_to_nir.c air_k18_build): a module with function constants and
// branches. Before it plans the CFG the translator folds what the constants decide (static_init_foldable_global_values,
// fold_static_initializer_constants, prune_constant_cfg_edges): the load of rk18_pick's global becomes its literal (the
// index of w is no load: not data), the branch on rk18_twice goes to one arm (the other arm's blocks dropped), and the
// argument rk18_twice gates is unwrapped or disabled (specialize_function_constant_metadata). Its wrapper keeps no
// descriptor of w or extra, and with part 1 the road says so itself, reading the CFG and the values as the translator
// folds them.
#include <metal_stdlib>
using namespace metal;
constant bool rk18_twice [[function_constant(0)]];
constant int rk18_pick [[function_constant(1)]];
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk18_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
fragment float4 rk18_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]],
                        constant float4 *extra [[buffer(1), function_constant(rk18_twice)]])
{
   float4 acc = w[rk18_pick];
#pragma clang loop unroll(disable)
   for (int i = 0; i < 4; i++)
      acc += w[i];
   if (rk18_twice) {
      acc *= 2.0f;
#pragma clang loop unroll(disable)
      for (int j = 0; j < 2; j++)
         acc = acc * 0.5f + extra[j];
   }
   if (in.uv.x > 0.0f)
      acc += w[4];
   return acc;
}
