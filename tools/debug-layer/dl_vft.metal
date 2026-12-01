// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// debug_layer_test's "vft" check: a kernel that calls through a visible function table (as tools/air-nir's vft_k), its
// functions in the same library
#include <metal_stdlib>
using namespace metal;
using dl_fn = float(float, uint);
[[visible]] float dl_a(float x, uint i) { return x * 2.0f + 1.0f; }
[[visible]] float dl_b(float x, uint i) { return x - float(i); }
kernel void dl_vft(device float *out [[buffer(0)]], device const float *in [[buffer(1)]], device const uint *sel [[buffer(2)]],
                   visible_function_table<dl_fn> t [[buffer(3)]], uint i [[thread_position_in_grid]])
{
   out[i] = t[sel[i]](in[i], i) + t[1](in[i], 0u);
}
