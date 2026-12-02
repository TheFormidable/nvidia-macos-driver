// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31, the linked functions' measure: the same custom effect keeping its layers in a local object (an alloca and a
// pointer store in its text: the translator's text inliner runs on the linked text) and reading neither buffer it is
// handed: the shape whose reflection 3.0.53 asked the translator for, and crashed on in SecurityAgent
#include <metal_stdlib>
using namespace metal;
struct LmLayer { texture2d<half> t; float2 at; };
[[visible]] half4 custom_fn(float2 p, half4 c, constant uchar *g, device const uchar *args, texture2d<half> t0,
                            texture2d<half> t1, texture2d<half> t2)
{
   constexpr sampler s(filter::linear, address::clamp_to_edge);
   thread LmLayer ls[2] = { { t0, p }, { t1, p * 0.5f } };
   const uint i = uint(p.x) & 1u;
   return ls[i].t.sample(s, ls[i].at) * c;
}
