// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 18 (nvk_air_to_nir.c air_k18_sfold): CoreAnimation's configuration structure. A constant structure the static
// initializer fills from function constants, read through `select (dyn == 0), @config, %config_buffer` as
// FragmentShaderConfig is: the translator runs the static initializer and folds the loads of the fields it stored
// (meta/globals.rs fold_static_init_struct_fields), so the index of w is a literal and the branch on the mode one arm;
// its wrapper keeps no descriptor, and the road reads the module as so folded and says so itself.
#include <metal_stdlib>
using namespace metal;
constant int rk18e_mode [[function_constant(0)]];
constant int rk18e_pick [[function_constant(1)]];
constant bool rk18e_dyn [[function_constant(2)]];
struct Cfg { int mode; int pick; float scale; };
constant Cfg rk18e_cfg = { rk18e_mode, rk18e_pick, 0.5f };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk18e_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
fragment float4 rk18e_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], constant Cfg *dyn [[buffer(1)]])
{
   constant Cfg &c = rk18e_dyn ? *dyn : rk18e_cfg;
   float4 acc = w[c.pick];
   if (c.mode == 1) {
#pragma clang loop unroll(disable)
      for (int i = 0; i < 3; i++)
         acc += w[i];
   }
   return acc * c.scale;
}
