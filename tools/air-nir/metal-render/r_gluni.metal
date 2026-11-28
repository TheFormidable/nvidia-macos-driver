// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 13: a GL program's uniform buffers (Apple's GL compiler names them vs_uniform_buffer and fs_uniform_buffer,
// constant and only read). Both roads make a variant that reads them from a uniform buffer (binding 641), which a draw
// takes when the bound buffer holds the bytes it reads, and the pipeline that reads them through the table otherwise
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float4 c; };
vertex VOut rgu_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]], constant float4 *vs_uniform_buffer [[buffer(1)]])
{
   VOut o;
   o.pos = float4(p[vid] * vs_uniform_buffer[0].xy + vs_uniform_buffer[0].zw, 0.5, 1);
   o.c = vs_uniform_buffer[2];
   return o;
}
fragment float4 rgu_fs(VOut in [[stage_in]], constant float4 *fs_uniform_buffer [[buffer(0)]])
{
   return in.c * fs_uniform_buffer[1] + fs_uniform_buffer[3];
}
