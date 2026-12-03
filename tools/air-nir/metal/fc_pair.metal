// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// fc_pair.metal (round 28): MPS's permute shape in our own words. Program-scope constants derived from a function
// constant by the module's static initializer, one of them a uchar2 that the compiler builds with an insertelement
// into a constant vector whose other lane is poison. Made without constants the function constant reads 0 and the pair
// is (0, 2); until round 27 the frontend's static-initializer evaluation did not know that pair and refused the kernel.
#include <metal_stdlib>
using namespace metal;

constant uint k28_user [[function_constant(7)]];
constant uchar k28_fwd = uchar(k28_user & 1u);
constant uchar k28_shift = uchar((k28_user >> 1) & 15u);
constant uchar2 k28_pair = (k28_fwd == 0 && k28_shift == 2) ? uchar2(1, 2) : uchar2(0, k28_fwd ? k28_shift : uchar(2 - k28_shift));

kernel void fc_pair(device uint *out [[buffer(0)]], uint i [[thread_position_in_grid]])
{
   const uchar2 p = k28_pair;
   out[i] = uint(p.x) * 1000u + uint(p.y) * 10u + uint(k28_shift) * 100000u + i * (uint(p.x) + uint(p.y) + 1u);
}
