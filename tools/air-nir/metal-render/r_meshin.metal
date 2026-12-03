// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21: a mesh function whose writes are in its own body (not in a helper): the driver's AIR text spells its mesh
// handle "captures(none)", which round 20's lowering left unreplaced, so every threadgroup wrote block 0 (the left
// quad lost, and over an indirect draw's header). Two quads, each threadgroup one: red left, blue right, alpha 0.5.
#include <metal_stdlib>
using namespace metal;
struct IV { float4 pos [[position]]; half4 vcolor; float alpha; };
struct IP { half4 pcolor; };
using IQ = metal::mesh<IV, IP, 4, 2, topology::triangle>;
struct IIn { IV v; IP p; };

[[mesh]] void mi_mesh(IQ m, uint tid [[thread_index_in_threadgroup]], uint3 tg [[threadgroup_position_in_grid]],
                      constant float4 *quads [[buffer(0)]], constant half4 *colors [[buffer(1)]])
{
   const float4 q = quads[tg.x];
   const half4 c = colors[tg.x];
   if (tid < 4) {
      IV v;
      v.pos = float4((tid & 1) ? q.z : q.x, (tid & 2) ? q.w : q.y, 0.0f, 1.0f);
      v.vcolor = c;
      v.alpha = 0.5f;
      m.set_vertex(tid, v);
   }
   if (tid < 2) {
      m.set_index(tid * 3 + 0, tid == 0 ? 0 : 1);
      m.set_index(tid * 3 + 1, tid == 0 ? 1 : 3);
      m.set_index(tid * 3 + 2, 2);
      IP p;
      p.pcolor = c.bgra;
      m.set_primitive(tid, p);
   }
   if (tid == 0)
      m.set_primitive_count(2);
}
fragment half4 mi_frag(IIn in [[stage_in]])
{
   return half4(in.v.vcolor.rgb, half(in.v.alpha));
}
