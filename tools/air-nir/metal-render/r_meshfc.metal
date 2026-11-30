// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21: a mesh pipeline whose outputs are gated by function constants (CoreAnimation's particle_gaussian_mesh
// does this): the lowering reads the pipeline's constants. A vertex colour present only with has_vcolor, a primitive
// colour only without it (a constant derived from it, as Apple's compiler makes for a negation), and a clip distance
// and a render-target layer whose constants are false (their writes are dropped with them).
#include <metal_stdlib>
using namespace metal;
constant bool has_vcolor [[function_constant(0)]];
constant bool use_clip [[function_constant(1)]];
constant bool layered [[function_constant(2)]];
constant bool no_vcolor = !has_vcolor;
struct FV {
   float4 pos [[position]];
   half4 vcolor [[function_constant(has_vcolor)]];
   float clip [[clip_distance, function_constant(use_clip)]];
   float alpha;
};
struct FP {
   half4 pcolor [[function_constant(no_vcolor)]];
   uint layer [[render_target_array_index, function_constant(layered)]];
};
using FQ = metal::mesh<FV, FP, 4, 2, topology::triangle>;
struct FIn { FV v; FP p; };

[[mesh]] void mf_mesh(FQ m, uint tid [[thread_index_in_threadgroup]], uint3 tg [[threadgroup_position_in_grid]],
                      constant float4 *quads [[buffer(0)]], constant half4 *colors [[buffer(1)]])
{
   const float4 q = quads[tg.x];
   const half4 c = colors[tg.x];
   if (tid < 4) {
      FV v;
      v.pos = float4((tid & 1) ? q.z : q.x, (tid & 2) ? q.w : q.y, 0.0f, 1.0f);
      if (has_vcolor)
         v.vcolor = c;
      if (use_clip)
         v.clip = -1.0f;
      v.alpha = 0.5f;
      m.set_vertex(tid, v);
   }
   if (tid < 2) {
      m.set_index(tid * 3 + 0, tid == 0 ? 0 : 1);
      m.set_index(tid * 3 + 1, tid == 0 ? 1 : 3);
      m.set_index(tid * 3 + 2, 2);
      FP p;
      if (no_vcolor)
         p.pcolor = c.bgra;
      if (layered)
         p.layer = 1;
      m.set_primitive(tid, p);
   }
   if (tid == 0)
      m.set_primitive_count(2);
}

fragment half4 mf_frag(FIn in [[stage_in]])
{
   const half4 c = has_vcolor ? in.v.vcolor : in.p.pcolor;
   return half4(c.rgb, half(in.v.alpha));
}
