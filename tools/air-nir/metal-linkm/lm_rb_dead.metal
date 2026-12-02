// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31, the linked functions' measure (tools/air-nir/linkm.sh): a custom effect of the signature macOS 26's RenderBox
// custom fragments call (custom_fn: position, colour, a constant block, a device buffer, three textures) that reads only
// its colour: every buffer it is handed is dead
#include <metal_stdlib>
using namespace metal;
[[visible]] half4 custom_fn(float2 p, half4 c, constant uchar *g, device const uchar *args, texture2d<half> t0,
                            texture2d<half> t1, texture2d<half> t2)
{
   return c * half(0.5h);
}
