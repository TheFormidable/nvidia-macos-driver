// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// unpack_unorm565_to_float and unpack_unorm565_to_half (air.unpack.unorm.rgb565, round 21: MoltenVK's BC1 decoders
// read it), as the translator unpacks it (dispatch_texture.rs lower_unpack_rgb565): x in bits 0..4, y in 5..10, z in
// 11..15 (the layout of Apple's own AIR runtimes of macOS 10.14), each over 31, 63, 31; every 16-bit value once, the
// half form stored as half (a conversion back to float in the kernel NIR folds away, fast math)
#include <metal_stdlib>
using namespace metal;
kernel void unpack565(device float4 *out [[buffer(0)]], device half4 *out_h [[buffer(1)]], uint i [[thread_position_in_grid]])
{
   const ushort w = ushort(i);
   out[i] = float4(unpack_unorm565_to_float(w), 0.0f);
   out_h[i] = half4(unpack_unorm565_to_half(w), 0.0h);
}
