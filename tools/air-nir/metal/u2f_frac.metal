// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21: the float of a ushort or a uchar plus a constant with a fraction. NAK makes such a conversion
// fadd(as_float(0x4B000000 | x), -2^23); built inexact, fast math folded the constant into -2^23 and lost the fraction
// (found as round 19's multiview note: [[amplification_id]] is a ushort)
#include <metal_stdlib>
using namespace metal;
kernel void u2f_frac(device float4 *out [[buffer(0)]], device const ushort *us [[buffer(1)]], device const uchar *uc [[buffer(2)]],
                     uint i [[thread_position_in_grid]])
{
   const float a = float(us[i]), b = float(uc[i]);
   out[i] = float4(a + 0.125f, b + 0.5f, a - 0.0625f, (b + 0.25f) * 2.0f);
}
