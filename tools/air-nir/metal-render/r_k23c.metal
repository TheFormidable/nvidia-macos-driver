// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 23 (kept-buffer port, piece 3): RenderBox's primitive_image shape. A noise texture a function constant leaves
// out, passed with the image texture to a helper (not inlined by Apple's compiler) that samples it only under a bit of
// a state another function constant gives (RenderBox's image_dither in its shader state), beside piece 1's Tables. The
// translator binds the disabled texture to a zero pointer and folds its sample to a null result (no data); the road's
// own translation drops the sample once the state is folded into the inlined helper. With round 23's piece 3 the road
// follows the disabled texture into the helper and decides the buffer (no SPIR-V made).
#include <metal_stdlib>
using namespace metal;
constant bool rk23c_dither [[function_constant(0)]];
constant uint rk23c_state [[function_constant(1)]];
struct Tables { half a[64]; half b[64]; };
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk23c_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = float2(p[vid].x * 0.5 + 0.5, 0.5 - p[vid].y * 0.5);
   return o;
}
__attribute__((noinline)) static half4 rk23c_image(uint state, texture2d<half> img, sampler s, texture2d<half> noise, float2 uv)
{
   half4 c = img.sample(s, uv);
   if (state & 0x80000000u) {
      constexpr sampler ns(filter::nearest);
      c.rgb += noise.sample(ns, uv * 0.03125).rgb * 0.0625h;
   }
   return c;
}
__attribute__((noinline)) static half rk23c_out(uint m, device const Tables *t, uint ix)
{
   device const half *arr = (m & 1u) ? t->b : t->a;
   return arr[ix];
}
fragment float4 rk23c_fs(VOut in [[stage_in]], texture2d<half> img [[texture(0)]], sampler smp [[sampler(0)]],
                         texture2d<half> noise [[texture(3), function_constant(rk23c_dither)]],
                         constant uint4 *w [[buffer(0)]], device const Tables *t [[buffer(4)]])
{
   const half k = rk23c_out(w[0].y, t, w[0].x & 63u);
   return float4(rk23c_image(rk23c_state, img, smp, noise, in.uv) * k);
}
