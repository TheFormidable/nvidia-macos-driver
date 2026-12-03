// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// r_k31_choice's visible function: two textures kept in a local array of layers, the one at a run-time index sampled
#include <metal_stdlib>
using namespace metal;
struct RK31CLayer { texture2d<float> t; float2 uv; };
[[visible]] float4 rk31c_fx(texture2d<float> a, texture2d<float> b, float2 uv, uint k)
{
   constexpr sampler s(filter::nearest, address::repeat);
   thread RK31CLayer ls[2] = { { a, uv }, { b, uv } };
   return ls[k].t.sample(s, ls[k].uv);
}
