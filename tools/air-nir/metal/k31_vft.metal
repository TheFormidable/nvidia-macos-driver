// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31: a visible function table whose functions are handed a buffer none of them reads, one of them keeping the
// texture it is handed in a local object (an alloca and a pointer store: the translator's text inliner runs on the
// linked text and does not splice the table's functions, which are not internal): the buffer's reflected access was
// asked of the translator before round 31 (the shape of RenderBox's custom effects, through a table); the functions are
// k31_vft_fx.metal's
#include <metal_stdlib>
using namespace metal;
using k31_fn = float(float, uint, device const uchar *, texture2d<float>);

kernel void k31_vft(device float *out [[buffer(0)]], device const float *in [[buffer(1)]], device const uint *sel [[buffer(2)]],
                    visible_function_table<k31_fn> t [[buffer(3)]], device const uchar *aux [[buffer(4)]],
                    texture2d<float> tx [[texture(0)]], uint i [[thread_position_in_grid]])
{
   out[i] = t[sel[i]](in[i], i, aux, tx);
}
