// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: a kernel's [[stage_in]] read through the compute pipeline's stage-input layout (MTLStageInputOutputDescriptor):
// float3, half4, uint2, uchar4 normalized, int and float2 attributes from four buffers, stepped by the grid position x,
// by y over a rate of 2, by x over 3 and not at all; a float2 into a float4 member has its missing lanes 0 and 1
#include <metal_stdlib>
using namespace metal;
struct In {
   float3 p [[attribute(0)]];
   float4 c [[attribute(1)]];
   uint2 id [[attribute(2)]];
   float4 n [[attribute(3)]];
   int s [[attribute(4)]];
   float4 q [[attribute(5)]];
};
kernel void stage_in_k(In in [[stage_in]], device float4 *out [[buffer(0)]], uint2 g [[thread_position_in_grid]])
{
   const uint i = g.y * 8u + g.x;
   out[i * 6u + 0u] = float4(in.p, 2.0f);
   out[i * 6u + 1u] = in.c;
   out[i * 6u + 2u] = float4(float(in.id.x), float(in.id.y), 0.0f, 0.0f);
   out[i * 6u + 3u] = in.n;
   out[i * 6u + 4u] = float4(float(in.s), 0.0f, 0.0f, 0.0f);
   out[i * 6u + 5u] = in.q;
}
