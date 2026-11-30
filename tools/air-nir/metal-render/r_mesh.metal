// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 20: mesh and object stages (the plugin's mesh lowering: a kernel writes each threadgroup's vertices,
// primitives and indices, a generated vertex function reads them back). Two quads, the target's halves: each
// threadgroup one quad of four vertices and two triangles, its colour a primitive attribute, its alpha a vertex one
// (the same at each vertex, so interpolation gives it exactly).
#include <metal_stdlib>
using namespace metal;
struct MV { float4 pos [[position]]; float alpha; };
struct MP { half4 color; };
using MQ = metal::mesh<MV, MP, 4, 2, topology::triangle>;
struct MIn { MV v; MP p; };

static void mq_quad(MQ m, uint tid, float4 q, half4 c)
{
   if (tid < 4) {
      MV v;
      v.pos = float4((tid & 1) ? q.z : q.x, (tid & 2) ? q.w : q.y, 0.0f, 1.0f);
      v.alpha = 1.0f;
      m.set_vertex(tid, v);
   }
   if (tid < 2) {
      m.set_index(tid * 3 + 0, tid == 0 ? 0 : 1);
      m.set_index(tid * 3 + 1, tid == 0 ? 1 : 3);
      m.set_index(tid * 3 + 2, 2);
      MP p;
      p.color = c;
      m.set_primitive(tid, p);
   }
   if (tid == 0)
      m.set_primitive_count(2);
}

[[mesh]] void mq_mesh(MQ m, uint tid [[thread_index_in_threadgroup]], uint3 tg [[threadgroup_position_in_grid]],
                      constant float4 *quads [[buffer(0)]], constant half4 *colors [[buffer(1)]])
{
   mq_quad(m, tid, quads[tg.x], colors[tg.x]);
}

struct MPay { float4 quad[2]; half4 color[2]; };

[[object]] void mq_obj(object_data MPay &pl [[payload]], mesh_grid_properties mgp, uint tid [[thread_index_in_threadgroup]],
                       constant float4 *quads [[buffer(0)]], constant half4 *colors [[buffer(1)]])
{
   if (tid < 2) {
      pl.quad[tid] = quads[tid];
      pl.color[tid] = colors[tid];
   }
   if (tid == 0)
      mgp.set_threadgroups_per_grid(uint3(2, 1, 1));
}

[[mesh]] void mq_mesho(MQ m, const object_data MPay &pl [[payload]], uint tid [[thread_index_in_threadgroup]],
                       uint3 tg [[threadgroup_position_in_grid]])
{
   mq_quad(m, tid, pl.quad[tg.x], pl.color[tg.x]);
}

fragment half4 mq_frag(MIn in [[stage_in]])
{
   return half4(in.p.color.rgb, half(in.v.alpha));
}
