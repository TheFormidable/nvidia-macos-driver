// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// round 14: a pipeline with no fragment function (a depth-only pass): the vertex stage alone writes a sloped depth into
// a depth attachment, with no colour attachment
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; };
vertex VOut rnf_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], (p[vid].x + 1.0f) * 0.25f + (p[vid].y + 1.0f) * 0.125f, 1);
   return o;
}
