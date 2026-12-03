// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 20: a visible function table: the slot read from a buffer, the call through it (the link's dispatcher), and a
// call through a slot the kernel names; the table's functions are vft_fx.metal's
#include <metal_stdlib>
using namespace metal;
using vft_fn = float(float, uint);

kernel void vft_k(device float *out [[buffer(0)]], device const float *in [[buffer(1)]], device const uint *sel [[buffer(2)]],
                  visible_function_table<vft_fn> t [[buffer(3)]], uint i [[thread_position_in_grid]])
{
   out[i] = t[sel[i]](in[i], i) + t[1](in[i], 0u);
}

// the table handed to a helper, and a function pointer of it handed to another (the link's flow through helper
// parameters and its pointer-slot parameters)
__attribute__((noinline)) static float vft_call(visible_function_table<vft_fn> t, uint s, float x, uint i) { return t[s](x, i); }
__attribute__((noinline)) static float vft_apply(vft_fn *f, float x, uint i) { return f(x, i); }

kernel void vft_h(device float *out [[buffer(0)]], device const float *in [[buffer(1)]], device const uint *sel [[buffer(2)]],
                  visible_function_table<vft_fn> t [[buffer(3)]], uint i [[thread_position_in_grid]])
{
   out[i] = vft_call(t, sel[i], in[i], i) + vft_apply(t[(sel[i] + 1u) % 4u], in[i], i);
}
