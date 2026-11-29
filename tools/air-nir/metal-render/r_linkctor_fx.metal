// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// r_linkctor's visible function, in a module of its own with its own static initializer (constants computed from the
// same function constant index, which the link carries from the fragment)
#include <metal_stdlib>
using namespace metal;
constant uint rlcx_n [[function_constant(0)]];
constant float rlcx_k = float(rlcx_n + 3u) * 0.0625f;
[[visible]] float4 rlc_fx(float2 uv)
{
   return float4(uv.y * rlcx_k, uv.x * rlcx_k, rlcx_k, 0);
}
