// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31, the linked functions' measure: the same custom effect reading everything it is handed (its arguments
// buffer, the constant block and its textures)
#include <metal_stdlib>
using namespace metal;
[[visible]] half4 custom_fn(float2 p, half4 c, constant uchar *g, device const uchar *args, texture2d<half> t0,
                            texture2d<half> t1, texture2d<half> t2)
{
   constexpr sampler s(filter::nearest);
   const float4 k = *(device const float4 *)args;
   const float m = float(g[0]) / 255.0f;
   return half4(t0.sample(s, p) * half(k.x) + t1.sample(s, p * k.y) + t2.read(uint2(p)) * half(m)) * c;
}
