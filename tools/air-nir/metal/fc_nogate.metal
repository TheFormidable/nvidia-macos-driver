// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 19: a kernel made without function-constant values (newFunctionWithName:) whose buffer is gated by a constant
// the static initializer derives (kHalf = !kFloat, as MPS's isWeightHalf): kFloat reads 0, so kHalf is true and the
// half buffer is bound and read (the translator's meta::present_gated_buffer_role), the float one is not
#include <metal_stdlib>
using namespace metal;
constant bool kFloat [[function_constant(0)]];
constant bool kHalf = !kFloat;
kernel void fc_nogate(device float *out [[buffer(0)]], device const half *h [[buffer(1), function_constant(kHalf)]],
                      device const float *f [[buffer(2), function_constant(kFloat)]], uint gid [[thread_position_in_grid]])
{
   if (kHalf)
      out[gid] = float(h[gid]) * 2.0f;
   else
      out[gid] = f[gid];
}
