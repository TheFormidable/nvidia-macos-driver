// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: a kernel that calls a visible function linked at pipeline creation (the compute descriptor's
// linkedFunctions, vis_k_fx.metal): on the road the linked text is made without the translator, as a render stage's is
#include <metal_stdlib>
using namespace metal;

[[visible]] float visk_fx(float x, uint i);

kernel void vis_k(device float *out [[buffer(0)]], device const float *in [[buffer(1)]], uint i [[thread_position_in_grid]])
{
   out[i] = visk_fx(in[i], i) + 0.25f;
}
