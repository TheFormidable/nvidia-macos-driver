// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31, the linked functions' measure: lm_ift_k's triangle intersection function (accepts half of each triangle)
#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace raytracing;
[[intersection(triangle, triangle_data, instancing)]] bool lm_isect(float2 bary [[barycentric_coord]])
{
   return bary.x < 0.5f;
}
