// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 30: what the road's descriptor retry asked the translator's module about, in our own words: buffers indexed with
// values read from memory (kept bounds-checked by the frontend's own analysis, as by the translator), each reached the way
// that sent the frontend to the translator until round 29 and that it now decides itself from the AIR and Metal's
// resource contract (NVMTL_AIR_NIR2_OWN_DOUBTS). Every access lies inside its buffer or wholly past its end, where both
// roads agree (0, or dropped): only an access that straddles the end, or lies past 4 GiB, depends on an element form.
//   rk30w_fs  a ulong table read at such an index: 64-bit values (the frontend's own form: each access as itself, whole)
//   rk30s_fs  a float and a ulong buffer written at such an index: stores
//   rk30a_fs  a pointer into one of two such buffers, chosen by an if and an else (a phi of two buffers' pointers): both
//             kept, the descriptor chosen with the offset, as the translator's module joins its two storage buffers
//             (until round 29 a pointer used as a value, which asked the translator's module)
//   rk30b_fs  an argument buffer of a pointer and a scale, an array of them indexed with such a value (an argument kind
//             the kept-buffer port does not cover): kept, its pointer a 64-bit value read in the frontend's own form
//             (until round 29 the frontend did not count it among the buffers indexed with data, and read it at its
//             address where the translator keeps it)
#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; };
vertex VOut rk30_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]]) { VOut o; o.pos = float4(p[vid], 0, 1); return o; }

fragment float4 rk30w_fs(VOut in [[stage_in]], device const uint *idx [[buffer(0)]], device const ulong *tab [[buffer(1)]])
{
   const uint p = uint(in.pos.x) + uint(in.pos.y) * 64;
   const uint k = idx[p];
   const ulong v = tab[k];
   return float4(float(uint(v & 0xffffffUL)), float(uint(v >> 40)), float(k), 1);
}

fragment float4 rk30s_fs(VOut in [[stage_in]], device const uint *idx [[buffer(0)]], device float *of [[buffer(1)]],
                         device ulong *ol [[buffer(2)]])
{
   const uint p = uint(in.pos.x) + uint(in.pos.y) * 64;
   const uint k = idx[p];
   of[k] = float(p) * 0.5f;
   ol[k] = ulong(p) * 0x100000001UL ^ 0x0123456789abcdefUL;
   return float4(float(k), float(p), 0, 1);
}

fragment float4 rk30a_fs(VOut in [[stage_in]], device const uint *idx [[buffer(0)]], device const float4 *ta [[buffer(1)]],
                         device const float4 *tb [[buffer(2)]])
{
   const uint p = uint(in.pos.x) + uint(in.pos.y) * 64;
   const uint k = idx[p] & 1023u;
   device const float4 *q = (k & 1u) ? ta + k : tb + (k ^ 5u);
   return q[0] * float((k & 3u) + 1u) + q[1];
}

struct K30Arg { device const float4 *data [[id(0)]]; float scale [[id(1)]]; };

fragment float4 rk30b_fs(VOut in [[stage_in]], device const uint *idx [[buffer(0)]], device const K30Arg *args [[buffer(3)]])
{
   const uint p = uint(in.pos.x) + uint(in.pos.y) * 64;
   const uint k = idx[p];
   device const K30Arg &a = args[k & 3u];
   return a.data[k & 15u] * a.scale;
}
