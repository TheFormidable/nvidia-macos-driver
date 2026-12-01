// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 25: an int3 function constant (VFX's probe_grid form: Apple's compiler makes a vector constant an
// MTL_FC_INIT_ global its static initializer copies into the global the kernel reads). plugin_run makes the same
// function with two values and without any (it reads 0, as the translator reads a constant left out), and checks
// three different results: a pipeline made with one value is never served for another.
#include <metal_stdlib>
using namespace metal;

constant int3 grid_fc [[function_constant(5)]];

kernel void fc_vec(device int *out [[buffer(0)]], uint i [[thread_position_in_grid]])
{
   const int3 g = grid_fc;
   out[i] = g.x * 10000 + g.y * 100 + g.z + int(i) * (g.x + g.y + g.z);
}
