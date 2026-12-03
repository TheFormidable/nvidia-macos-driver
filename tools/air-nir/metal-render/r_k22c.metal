// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 22 (kept-buffer port, piece 1, part c): RenderBox's Gradient::color shape, its small stops walked with a byte
// cursor. A helper with branches called in the block of a switch (its splice leaves the switch to the continuation);
// a loop whose pointer phi advances a byte cursor through a constant buffer by a stride the constants decide, its exit
// read from the stops; the merge's pointer phi read as an array of stops; a select of two arrays of a buffer the
// constants disable; a switch whose cases and another switch's share its merge side by side (accumulator_shape). The
// translator makes the buffer raw and lowers the phis to byte offsets, none of them data: not kept. The road reads the
// same and decides it (no SPIR-V made).
#include <metal_stdlib>
using namespace metal;
constant bool rk22c_tables [[function_constant(0)]];
constant uint rk22c_mode [[function_constant(1)]];
struct VOut { float4 pos [[position]]; float2 uv; };
struct Stop { half pos; half scale; };
struct Stops { Stop s[16]; };
struct Tables { half a[64]; half b[64]; };
vertex VOut rk22c_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float rk22c_fold(uint m, float x)
{
   switch (m & 3u) {
   case 0: return x;
   case 1: return x * 0.5f;
   case 2: return x + 0.25f;
   default: return 1.0f - x;
   }
}
__attribute__((noinline)) static float rk22c_shape(uint m, float x)
{
   switch ((m >> 6) & 3u) {
   case 1:
      if (m & 0x400u)
         return x * 2.0f;
      return x + 1.0f;
   case 2: {
      float y = (m & 0x400u) ? x * 3.0f : x - 1.0f;
      switch ((m >> 8) & 3u) {
      case 0: return y * 0.5f;
      case 1: return y + 0.5f;
      case 2: return y - 0.5f;
      }
      break;
   }
   default:
      return x;
   }
   return 0.0f;
}
__attribute__((noinline)) static float4 rk22c_color(uint m, float x, constant Stops &st, device const Tables *tab, float u)
{
   const float t = rk22c_fold(m, x);
   switch ((m >> 2) & 3u) {
   case 0: {
      constant uchar *p = (constant uchar *)&st.s[0];
      const uint stride = ((m >> 4) & 1u) ? 8u : 4u;
      int n = 6;
      float h = 0.0f;
      do {
         p += stride;
         h += float(*(constant half *)p);
         n--;
      } while (n > 0 && h < t * 64.0f);
      constant Stop *q = (constant Stop *)p;
      return float4(h, float(q[1].pos), float(q[1].scale), t);
   }
   case 1:
      return float4(t);
   default:
      if (u > 4.0f) {   /* never on the quad: the disabled buffer's reads stay in code the constants do not fold */
         device const half *arr = (m & 0x100u) ? tab->a : tab->b;
         return float4(float(arr[uint(u) & 63u]), t, 0.0f, 1.0f);
      }
      return float4(0.0f);
   }
}
fragment float4 rk22c_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], constant Stops &st [[buffer(1)]],
                         device const Tables *tab [[buffer(2), function_constant(rk22c_tables)]])
{
   const float x = rk22c_shape(rk22c_mode, w[0].x);
   return rk22c_color(rk22c_mode, x, st, tab, in.uv.x);
}
