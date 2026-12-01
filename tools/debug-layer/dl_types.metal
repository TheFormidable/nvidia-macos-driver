// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/debug-layer: one argument of each texture type, for the reflection's textureType (debug_layer_test.m)
#include <metal_stdlib>
using namespace metal;

kernel void dl_types(texture2d<float, access::read> t2 [[texture(0)]], texture2d_array<float, access::read> t2a [[texture(1)]],
                     texture3d<float, access::read> t3 [[texture(2)]], texturecube<float, access::sample> tc [[texture(3)]],
                     texturecube_array<float, access::sample> tca [[texture(4)]], texture2d_ms<float, access::read> tms [[texture(5)]],
                     texture_buffer<float, access::read> tb [[texture(6)]], texture1d<float, access::read> t1 [[texture(7)]],
                     texture1d_array<float, access::read> t1a [[texture(8)]], sampler s [[sampler(0)]],
                     device float *out [[buffer(0)]], uint i [[thread_position_in_grid]])
{
   out[i] = t2.read(uint2(0)).x + t2a.read(uint2(0), 0).x + t3.read(uint3(0)).x + tc.sample(s, float3(1, 0, 0)).x +
            tca.sample(s, float3(1, 0, 0), 0).x + tms.read(uint2(0), 0).x + tb.read(0u).x + t1.read(0u).x + t1a.read(0u, 0u).x;
}

