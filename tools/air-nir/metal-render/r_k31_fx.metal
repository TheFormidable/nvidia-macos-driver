// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// r_k31's visible function, in a module of its own (linked into rk31l_fs when its pipeline is made): it does not read
// the buffer it is handed, and it keeps its texture in a local object (an alloca and a pointer store in its text).
// Built with -fno-strict-aliasing (plugin-run.sh): no !tbaa in its text, so the linked text parses before round 31 too
// (r_k31md_fx is the same effect with them)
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
