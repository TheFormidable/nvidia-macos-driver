// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: an A8Unorm colour attachment beside an RGBA8 one: Vulkan's R8 image holds Metal's alpha in its red lane, and
// the fragment's float4 output to it stores its alpha in every lane (the translator's A8 variant); the float one is as
// written, a half4 output to the A8 one widened first
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; };
vertex VOut ra8_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   return o;
}
struct FOut { half4 a [[color(0)]]; float4 c [[color(1)]]; };
fragment FOut ra8_fs(VOut in [[stage_in]])
{
   FOut o;
   const float x = floor(in.pos.x) / 64.0f;
   o.a = half4(0.9h, 0.1h, 0.2h, half(x));
   o.c = float4(0.25f, x, 0.75f, 0.5f);
   return o;
}
