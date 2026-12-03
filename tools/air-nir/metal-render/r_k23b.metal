// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 23 (kept-buffer port, piece 2): RenderBox's alpha_effect shape. A texture and a sampler the fragment passes to a
// helper (not inlined by Apple's compiler) that samples it, beside a structure of two fixed arrays read at an index
// from data (piece 1's Tables). The emitter passes the handles as they are and inlines the helper into the entry, so
// its sample is the entry's own; with round 23's piece 2 the road reads the helper's parameters as the entry's texture
// and sampler and decides the buffer (no SPIR-V made).
#include <metal_stdlib>
using namespace metal;
struct Tables { half a[64]; half b[64]; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk23b_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = float2(p[vid].x * 0.5 + 0.5, 0.5 - p[vid].y * 0.5);
   return o;
}
__attribute__((noinline)) static half4 rk23b_effect(texture2d<half> tex, sampler s, float2 uv, half k)
{
   return tex.sample(s, uv) * k;
}
__attribute__((noinline)) static half rk23b_out(uint m, device const Tables *t, uint ix)
{
   device const half *arr = (m & 1u) ? t->b : t->a;
   return arr[ix];
}
fragment float4 rk23b_fs(VOut in [[stage_in]], texture2d<half> tex [[texture(0)]], sampler smp [[sampler(0)]],
                         constant uint4 *w [[buffer(0)]], device const Tables *t [[buffer(4)]])
{
   const uint ix = w[0].x & 63u;
   const half k = rk23b_out(w[0].y, t, ix);
   return float4(rk23b_effect(tex, smp, in.uv, k));
}
