// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: a fragment's [[stencil]] export, which NVIDIA GPUs cannot do: the translator lowers it to a discard unless
// the value has the bit the plugin pushes and the plugin replays the draw per stencil bit; the road does the same
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; };
vertex VOut rst_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0.5, 1);
   return o;
}
struct FOut { float4 c [[color(0)]]; uint s [[stencil]]; };
fragment FOut rst_fs(VOut in [[stage_in]])
{
   FOut o;
   o.c = float4(0.25, 0.5, 0.75, 1.0);
   o.s = (uint(in.pos.x) * 7u + uint(in.pos.y) * 13u) & 0xffu;
   return o;
}
