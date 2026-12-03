// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: a buffer argument under a gate the static initializer computes from a constant and whether it is given
// (is_function_constant_defined), which the translator's reflection works out by its own evaluation of the
// initializer's text; the frontend's reflection must give the same, so the function is made without the translator.
#include <metal_stdlib>
using namespace metal;

constant uint mode_fc [[function_constant(0)]];
constant bool mode_given = is_function_constant_defined(mode_fc);
constant bool use_b = mode_given && mode_fc > 2u;

kernel void fc_gate(device float *out [[buffer(0)]], device const float *b [[buffer(1), function_constant(use_b)]],
                    uint i [[thread_position_in_grid]])
{
   out[i] = use_b ? b[i] * 2.0f + float(mode_fc) : float(i) + float(mode_given ? mode_fc : 100u);
}
