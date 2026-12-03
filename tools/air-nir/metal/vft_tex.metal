// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21: a visible function table of the signature RenderBox's uber_fragment 867b calls (its custom effects: three
// textures, a position, a colour and two device byte pointers handed to the linked function); the functions are
// vft_tex_fx.metal's
#include <metal_stdlib>
using namespace metal;
using fx_fn = half4(texture2d<half>, texture2d<half>, texture2d<half>, float2, half4, device const uchar *, device const uchar *);

kernel void vft_tex(device half4 *out [[buffer(0)]], device const uint *sel [[buffer(1)]], device const uchar *args [[buffer(2)]],
                    visible_function_table<fx_fn> t [[buffer(3)]], device const uchar *extra [[buffer(4)]],
                    texture2d<half> t0 [[texture(0)]], texture2d<half> t1 [[texture(1)]], texture2d<half> t2 [[texture(2)]],
                    uint i [[thread_position_in_grid]])
{
   const float2 pos = float2(float(i % 16u), float(i / 16u));
   const half4 color = half4(half(i & 7u) * 0.125h, 0.5h, 1.0h, 0.25h);
   out[i] = t[sel[i]](t0, t1, t2, pos, color, args, extra);
}
