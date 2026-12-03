// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// r_k31_linkmd's visible function: r_k31_fx's effect built as Metal builds it (its loads carry !tbaa): the link appends
// its body to the entry's text with its own module's metadata numbers, which name nodes the linked text does not define
// (the translator's text reader reads no attachment; LLVM's parser refuses a node it does not have). Round 31: the
// plugin drops the linked text's optimization hints before the frontend reads it
#include <metal_stdlib>
using namespace metal;
struct RK31Layer { texture2d<float> t; float2 uv; };
[[visible]] float4 rk31l_fx(texture2d<float> t, device const uchar *args, float2 uv)
{
   constexpr sampler s(filter::nearest, address::repeat);
   thread RK31Layer ls[2] = { { t, uv }, { t, uv } };
   const uint i = uint(uv.x * 64.0f) & 1u;
   return ls[i].t.sample(s, ls[i].uv);
}
