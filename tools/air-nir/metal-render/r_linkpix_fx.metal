// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// r_linkpix's visible function: a sample through the sampler it is handed (bound with pixel coordinates)
#include <metal_stdlib>
using namespace metal;
[[visible]] float4 rlp_fx(texture2d<float> t, sampler s, float2 c) { return t.sample(s, c); }
