// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31, the linked functions' measure: a kernel that intersects through an intersection function table (its
// triangle intersection function linked at the pipeline: lm_ift_fx.metal), the third kind of link the plugin makes
#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace raytracing;
kernel void lm_ift_k(device float *out [[buffer(0)]], instance_acceleration_structure accel [[buffer(1)]],
                     intersection_function_table<triangle_data, instancing> table [[buffer(2)]],
                     uint i [[thread_position_in_grid]])
{
   intersector<triangle_data, instancing> isect;
   ray r(float3(float(i % 8u) * 0.25f, float(i / 8u) * 0.25f, -1.0f), float3(0.0f, 0.0f, 1.0f));
   intersection_result<triangle_data, instancing> res = isect.intersect(r, accel, 0xffu, table);
   out[i] = res.type == intersection_type::triangle ? res.distance : -1.0f;
}
