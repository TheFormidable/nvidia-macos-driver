// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 20: simdgroup_matrix_8x8 as the translator lowers it without its cooperative-matrix path: each SIMD group
// loads its 8x8 A and (transposed) B, multiplies and accumulates onto a filled C, stores D and the transpose of A times
// a diagonal; the check computes every element on the CPU as fused multiply-adds in k order
#include <metal_stdlib>
using namespace metal;
kernel void sgmat_mac(device const float *a [[buffer(0)]], device const float *bm [[buffer(1)]], device float *out [[buffer(2)]],
                      ushort sg [[simdgroup_index_in_threadgroup]], uint tg [[threadgroup_position_in_grid]],
                      ushort nsg [[simdgroups_per_threadgroup]])
{
   const uint m = tg * nsg + sg;
   simdgroup_float8x8 A, B, D, E;
   simdgroup_float8x8 C = make_filled_simdgroup_matrix<float, 8, 8>(0.5f);
   simdgroup_float8x8 I = simdgroup_float8x8(2.0f);
   simdgroup_float8x8 Z = make_filled_simdgroup_matrix<float, 8, 8>(0.0f);
   simdgroup_load(A, a + m * 64, 8);
   simdgroup_load(B, bm + m * 64, 8, ulong2(0), true);
   simdgroup_multiply_accumulate(D, A, B, C);
   simdgroup_store(D, out + m * 128, 8);
   simdgroup_multiply_accumulate(E, A, I, Z);
   simdgroup_store(E, out + m * 128 + 64, 8, ulong2(0), true);
}
