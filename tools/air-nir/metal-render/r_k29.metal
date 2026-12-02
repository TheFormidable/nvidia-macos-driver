// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 29: the shape of a particle renderer's vertex function, in our own words. Two device buffers read at an index from
// data (the frontend keeps both as storage-buffer descriptors, as the translator does: runtime arrays), the second one
// optional, tested against null before it is read ("if (colors)"), and a constant buffer under a gate that the static
// initializer computes from whether a function constant is defined (made without constants: defined false, the gate
// true). Until round 28 the frontend refused the null test of a pointer into a buffer it reads through a descriptor (a
// pointer used as a value), and could not read the gate made without constants, so it asked the translator's module
// (the descriptor retry) and then refused the function: the SPIR-V road made it. rk29ab_vs adds an argument buffer (an
// argument kind the kept-buffer port does not cover), which leaves its buffers decided by the frontend's own analysis
// ("when in doubt, keep") with the null test the only use of the pointer as a value.
#include <metal_stdlib>
using namespace metal;

constant bool k29_v2_real [[function_constant(3)]];
constant bool k29_v1 = !is_function_constant_defined(k29_v2_real) || !k29_v2_real;

struct VOut { float4 pos [[position]]; float4 col; };
struct K29Args { float scale [[id(0)]]; float bias [[id(1)]]; };

vertex VOut rk29_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]], constant uint4 *w [[buffer(1)]],
                    constant float4 *gated [[buffer(2), function_constant(k29_v1)]],
                    device const float4 *tab [[buffer(4)]], device const float4 *colors [[buffer(5)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   const uint ix = w[0].x & 15u;
   float4 c = tab[ix];
   if (colors)
      c *= colors[(ix + w[0].y) & 15u];
   else
      c *= float4(0.5);
   if (k29_v1)
      c += gated[0];
   o.col = c;
   return o;
}

vertex VOut rk29ab_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]], constant uint4 *w [[buffer(1)]],
                      constant K29Args &args [[buffer(3)]], device const float4 *tab [[buffer(4)]],
                      device const float4 *colors [[buffer(5)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   const uint ix = w[0].x & 15u;
   float4 c = tab[ix] * args.scale;
   if (colors != nullptr)
      c *= colors[(ix + w[0].y) & 15u];
   c += float4(args.bias);
   o.col = c;
   return o;
}

fragment float4 rk29_fs(VOut in [[stage_in]]) { return in.col; }
