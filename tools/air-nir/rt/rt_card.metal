// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// rt_card.metal (round 24): the kernels of rt_test.m's card test. rt_trace intersects a ray per thread with an instance
// acceleration structure (intersector<triangle_data, instancing>, as VFX's DDGI and ray-traced lighting kernels do) and
// writes the whole result; its mask, cull modes, forced opacity and accept-any choice come from a buffer, so the
// intersector's arguments are values the shader reads. rt_gated has the shape of VFX's kernels: the ray traced in a
// helper object holding the structure and an intersection function table that a function constant gates (the null
// table otherwise), a payload, the result chosen by a phi of two calls. rt_unused carries an instance structure it never
// reads (vfx_ddgi_border's shape). rt_prim (round 27) is MetalAbyss's rayOracle shape: intersector<triangle_data> over a
// primitive acceleration structure argument with no intersection function table (Apple's compiler passes the null one).
// rq_prim and rq_inst (round 28) are intersection queries over the same two structures, their options from the buffer
// as intersection_params (air.reset_intersection_query: the mask only with instancing, then the four parameters).
#include <metal_stdlib>
using namespace metal;
using namespace raytracing;

struct rt_out {
   uint type;
   float distance;
   uint primitive_id;
   uint geometry_id;
   uint instance_id;
   uint user_instance_id;
   float bu, bv;
   uint front;
   uint pad[3];
};

struct rt_params {
   uint width, height;
   uint mask;
   uint cull;       /* 0 none, 1 front, 2 back */
   uint opacity;    /* forced opacity: 0 none, 1 opaque, 2 non-opaque */
   uint any;        /* accept any intersection */
   uint ocull;      /* opacity cull: 0 none, 1 opaque, 2 non-opaque */
   uint gcull;      /* geometry cull: bit 0 triangles */
   float4 origin0;  /* xy: the grid's corner, z: the origins' depth */
   float4 step;     /* xy: the grid's step */
   float4 dir;      /* the rays' direction (not normalized) */
   float4 range;    /* x: min distance, y: max distance */
};

static ray rt_ray(constant rt_params &p, uint2 tid)
{
   ray r;
   r.origin = float3(p.origin0.x + p.step.x * (float(tid.x) + 0.5f), p.origin0.y + p.step.y * (float(tid.y) + 0.5f), p.origin0.z);
   r.direction = p.dir.xyz;
   r.min_distance = p.range.x;
   r.max_distance = p.range.y;
   return r;
}

static rt_out rt_pack(intersection_result<triangle_data, instancing> res)
{
   rt_out o;
   o.type = uint(res.type);
   o.distance = res.distance;
   o.primitive_id = res.primitive_id;
   o.geometry_id = res.geometry_id;
   o.instance_id = res.instance_id;
   o.user_instance_id = res.user_instance_id;
   o.bu = res.triangle_barycentric_coord.x;
   o.bv = res.triangle_barycentric_coord.y;
   o.front = res.triangle_front_facing ? 1u : 0u;
   o.pad[0] = o.pad[1] = o.pad[2] = 0xa5a5a5a5u;
   return o;
}

kernel void rt_trace(instance_acceleration_structure accel [[buffer(0)]],
                     device rt_out *out [[buffer(1)]],
                     constant rt_params &p [[buffer(2)]],
                     uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   intersector<triangle_data, instancing> isect;
   isect.set_triangle_cull_mode(p.cull == 1 ? triangle_cull_mode::front : p.cull == 2 ? triangle_cull_mode::back : triangle_cull_mode::none);
   isect.force_opacity(p.opacity == 1 ? forced_opacity::opaque : p.opacity == 2 ? forced_opacity::non_opaque : forced_opacity::none);
   isect.accept_any_intersection(p.any != 0);
   isect.set_opacity_cull_mode(p.ocull == 1 ? opacity_cull_mode::opaque : p.ocull == 2 ? opacity_cull_mode::non_opaque : opacity_cull_mode::none);
   isect.set_geometry_cull_mode(p.gcull & 1 ? geometry_cull_mode::triangle : geometry_cull_mode::none);
   out[tid.y * p.width + tid.x] = rt_pack(isect.intersect(rt_ray(p, tid), accel, p.mask));
}

constant uint rt_use_table [[function_constant(0)]];

struct rt_tracer {
   constant rt_params *p;
   instance_acceleration_structure accel;
   intersection_function_table<triangle_data, instancing> table;

   rt_out trace(ray r, uint mask)
   {
      intersector<triangle_data, instancing> isect;
      intersection_result<triangle_data, instancing> res;
      if (rt_use_table) {
         float3 payload = 0.0f;
         res = isect.intersect(r, accel, mask, table, payload);
      } else {
         res = isect.intersect(r, accel, mask);
      }
      return rt_pack(res);
   }
};

kernel void rt_gated(device rt_out *out [[buffer(1)]],
                     constant rt_params &p [[buffer(2)]],
                     instance_acceleration_structure accel [[buffer(0)]],
                     intersection_function_table<triangle_data, instancing> table [[buffer(3), function_constant(rt_use_table)]],
                     uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   rt_tracer t;
   t.p = &p;
   t.accel = accel;
   t.table = table;
   out[tid.y * p.width + tid.x] = t.trace(rt_ray(p, tid), p.mask);
}

kernel void rt_unused(device uint *out [[buffer(1)]],
                      constant rt_params &p [[buffer(2)]],
                      instance_acceleration_structure accel [[buffer(0)]],
                      uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   out[tid.y * p.width + tid.x] = tid.x * 3u + tid.y * 1000u + p.mask;
}

/* rt_ptr3: VFX's mesh reads, a float3 and a half3 through device pointers a buffer holds (a pointer the shader loads
 * from memory, read through its address with a null guard on the road) */
struct rt_src {
   device const float3 *p3;
   device const half3 *h3;
};

kernel void rt_ptr3(device float4 *out [[buffer(1)]],
                    constant rt_params &p [[buffer(2)]],
                    device const rt_src &src [[buffer(4)]],
                    uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   const uint i = tid.y * p.width + tid.x;
   const float3 a = src.p3[i];
   const half3 h = src.h3[i];
   out[i] = float4(a + float3(h), float(i));
}

/* rt_prim (round 27): a ray per thread against a primitive structure bound directly, no instancing and no table; the
 * intersector's options as rt_trace's (no mask: a primitive structure has no instances to mask) */
kernel void rt_prim(primitive_acceleration_structure accel [[buffer(0)]],
                    device rt_out *out [[buffer(1)]],
                    constant rt_params &p [[buffer(2)]],
                    uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   intersector<triangle_data> isect;
   isect.set_triangle_cull_mode(p.cull == 1 ? triangle_cull_mode::front : p.cull == 2 ? triangle_cull_mode::back : triangle_cull_mode::none);
   isect.force_opacity(p.opacity == 1 ? forced_opacity::opaque : p.opacity == 2 ? forced_opacity::non_opaque : forced_opacity::none);
   isect.accept_any_intersection(p.any != 0);
   /* round 28: the opacity and geometry cull modes too (the four parameters at a primitive family's places) */
   isect.set_opacity_cull_mode(p.ocull == 1 ? opacity_cull_mode::opaque : p.ocull == 2 ? opacity_cull_mode::non_opaque : opacity_cull_mode::none);
   isect.set_geometry_cull_mode(p.gcull & 1 ? geometry_cull_mode::triangle : geometry_cull_mode::none);
   intersection_result<triangle_data> res = isect.intersect(rt_ray(p, tid), accel);
   rt_out o;
   o.type = uint(res.type);
   o.distance = res.distance;
   o.primitive_id = res.primitive_id;
   o.geometry_id = res.geometry_id;
   o.instance_id = 0;
   o.user_instance_id = 0;
   o.bu = res.triangle_barycentric_coord.x;
   o.bv = res.triangle_barycentric_coord.y;
   o.front = res.triangle_front_facing ? 1u : 0u;
   o.pad[0] = o.pad[1] = o.pad[2] = 0xa5a5a5a5u;
   out[tid.y * p.width + tid.x] = o;
}

/* round 28: intersection queries. The query's options from the buffer; a triangle candidate is committed (the scene's
 * geometries are opaque unless forced: a forced non-opaque triangle comes back as a candidate) */
static intersection_params rt_qparams(constant rt_params &p)
{
   intersection_params ip;
   ip.set_triangle_cull_mode(p.cull == 1 ? triangle_cull_mode::front : p.cull == 2 ? triangle_cull_mode::back : triangle_cull_mode::none);
   ip.force_opacity(p.opacity == 1 ? forced_opacity::opaque : p.opacity == 2 ? forced_opacity::non_opaque : forced_opacity::none);
   ip.accept_any_intersection(p.any != 0);
   ip.set_opacity_cull_mode(p.ocull == 1 ? opacity_cull_mode::opaque : p.ocull == 2 ? opacity_cull_mode::non_opaque : opacity_cull_mode::none);
   ip.set_geometry_cull_mode(p.gcull & 1 ? geometry_cull_mode::triangle : geometry_cull_mode::none);
   return ip;
}

kernel void rq_prim(primitive_acceleration_structure accel [[buffer(0)]],
                    device rt_out *out [[buffer(1)]],
                    constant rt_params &p [[buffer(2)]],
                    uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   intersection_query<triangle_data> q(rt_ray(p, tid), accel, rt_qparams(p));
   while (q.next())
      if (q.get_candidate_intersection_type() == intersection_type::triangle)
         q.commit_triangle_intersection();
   rt_out o;
   const bool hit = q.get_committed_intersection_type() == intersection_type::triangle;
   o.type = hit ? 1u : 0u;
   o.distance = hit ? q.get_committed_distance() : 0.0f;
   o.primitive_id = hit ? q.get_committed_primitive_id() : 0u;
   o.geometry_id = hit ? q.get_committed_geometry_id() : 0u;
   o.instance_id = 0;
   o.user_instance_id = 0;
   const float2 bc = hit ? q.get_committed_triangle_barycentric_coord() : float2(0.0f);
   o.bu = bc.x;
   o.bv = bc.y;
   o.front = 0;   /* air.is_committed_triangle_front_facing_* is not carried by the translator (not compared) */
   o.pad[0] = o.pad[1] = o.pad[2] = 0xa5a5a5a5u;
   out[tid.y * p.width + tid.x] = o;
}

kernel void rq_inst(instance_acceleration_structure accel [[buffer(0)]],
                    device rt_out *out [[buffer(1)]],
                    constant rt_params &p [[buffer(2)]],
                    uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   intersection_query<instancing, triangle_data> q(rt_ray(p, tid), accel, p.mask, rt_qparams(p));
   while (q.next())
      if (q.get_candidate_intersection_type() == intersection_type::triangle)
         q.commit_triangle_intersection();
   rt_out o;
   const bool hit = q.get_committed_intersection_type() == intersection_type::triangle;
   o.type = hit ? 1u : 0u;
   o.distance = hit ? q.get_committed_distance() : 0.0f;
   o.primitive_id = hit ? q.get_committed_primitive_id() : 0u;
   o.geometry_id = hit ? q.get_committed_geometry_id() : 0u;
   o.instance_id = hit ? q.get_committed_instance_id() : 0u;
   o.user_instance_id = hit ? q.get_committed_user_instance_id() : 0u;
   const float2 bc = hit ? q.get_committed_triangle_barycentric_coord() : float2(0.0f);
   o.bu = bc.x;
   o.bv = bc.y;
   o.front = 0;   /* air.is_committed_triangle_front_facing_* is not carried by the translator (not compared) */
   o.pad[0] = o.pad[1] = o.pad[2] = 0xa5a5a5a5u;
   out[tid.y * p.width + tid.x] = o;
}

/* round 29: the query calls the two kernels above leave out, on the road since round 29 (air_rt_query): a candidate's
 * distance against the ray's minimum, abort after a candidate (with accept-any), the world-space ray's getters, and the
 * committed instance's transforms and object-space ray. pad[1] and pad[2] hold the kernel's own checks of those (the
 * ray's own values; the transforms take the object-space ray back to the world's and the world's origin to the object's) */
kernel void rq_more(instance_acceleration_structure accel [[buffer(0)]],
                    device rt_out *out [[buffer(1)]],
                    constant rt_params &p [[buffer(2)]],
                    uint2 tid [[thread_position_in_grid]])
{
   if (tid.x >= p.width || tid.y >= p.height)
      return;
   const ray r = rt_ray(p, tid);
   intersection_query<instancing, triangle_data> q(r, accel, p.mask, rt_qparams(p));
   while (q.next()) {
      if (q.get_candidate_intersection_type() != intersection_type::triangle)
         continue;
      if (q.get_candidate_triangle_distance() >= q.get_ray_min_distance())
         q.commit_triangle_intersection();
      if (p.any)
         q.abort();
   }
   rt_out o;
   const bool hit = q.get_committed_intersection_type() == intersection_type::triangle;
   o.type = hit ? 1u : 0u;
   o.distance = hit ? q.get_committed_distance() : 0.0f;
   o.primitive_id = hit ? q.get_committed_primitive_id() : 0u;
   o.geometry_id = hit ? q.get_committed_geometry_id() : 0u;
   o.instance_id = hit ? q.get_committed_instance_id() : 0u;
   o.user_instance_id = hit ? q.get_committed_user_instance_id() : 0u;
   const float2 bc = hit ? q.get_committed_triangle_barycentric_coord() : float2(0.0f);
   o.bu = bc.x;
   o.bv = bc.y;
   o.front = 0;
   const bool ok1 = all(q.get_world_space_ray_origin() == r.origin) && all(q.get_world_space_ray_direction() == r.direction) &&
                    q.get_ray_min_distance() == r.min_distance;
   bool ok2 = true;
   if (hit) {
      const float4x3 o2w = q.get_committed_object_to_world_transform(), w2o = q.get_committed_world_to_object_transform();
      const float3 oo = q.get_committed_ray_origin(), od = q.get_committed_ray_direction();
      const float3 wo = o2w * float4(oo, 1.0f), wd = o2w * float4(od, 0.0f), back = w2o * float4(r.origin, 1.0f);
      ok2 = all(abs(wo - r.origin) < 1e-3f) && all(abs(wd - r.direction) < 1e-3f) && all(abs(back - oo) < 1e-3f);
   }
   o.pad[0] = 0xa5a5a5a5u;
   o.pad[1] = ok1 ? 0xa5a5a5a5u : 0xbad1u;
   o.pad[2] = ok2 ? 0xa5a5a5a5u : 0xbad2u;
   out[tid.y * p.width + tid.x] = o;
}

