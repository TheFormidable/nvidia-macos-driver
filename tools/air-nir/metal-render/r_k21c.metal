// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 21 (kept-buffer port, part C1b, on the Mac): RenderBox's mask_color shape. The helper past the translator's
// plan budget (a switch of 52 cases on a field the entry fills from function constant 0) is called by a helper with a
// selection of its own (composite calls composite_color so), the field passed on through that helper's parameter: the
// translator splices the middle helper first, then the calls its body brought, so the selector is the constant once
// both are spliced; and after the switch a selection is left on values the fold does not know (composite_color's last
// one, floating_point_color and the opacity), a triangle that keeps its inferred merge. With this round the road reads
// both (air_k21_folds_up, air_k21_selection) and decides the entry's constant buffer, read at a self loop's counter.
#include <metal_stdlib>
using namespace metal;
constant uint rk21c_word [[function_constant(0)]];
struct VOut { float4 pos [[position]]; float2 uv; };
struct RK21CState { uint mode; uint flags; };
vertex VOut rk21c_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk21c_blend(float4 c, float2 uv, RK21CState st)
{
   float4 r = c;
   switch (st.mode) {
   case 0: r = c * 0.015625f + float4(uv, 0.0f, 0.0f); break;
   case 1: r = min(c, float4(0.03125f)) + 0.125f; break;
   case 2: r = max(c, float4(0.25f)) * 0.046875f; break;
   case 3: r = c - float4(uv * 0.0625f, 0.375f, 0.0625f); break;
   case 4: r = abs(c - 0.078125f) + float4(uv, uv) * 0.5f; break;
   case 5: r = c * c + 0.09375f; break;
   case 6: r = float4(uv.yx, c.xy) * 0.109375f + c.wzyx * 0.125f; break;
   case 7: r = (c + 0.25f) * (c - 0.125f); break;
   case 8: r = c * 0.140625f + float4(uv, 0.0f, 0.375f); break;
   case 9: r = min(c, float4(0.15625f)) + 0.5f; break;
   case 10: r = max(c, float4(0.0f)) * 0.171875f; break;
   case 11: r = c - float4(uv * 0.1875f, 0.125f, 0.1875f); break;
   case 12: r = abs(c - 0.203125f) + float4(uv, uv) * 0.25f; break;
   case 13: r = c * c + 0.21875f; break;
   case 14: r = float4(uv.yx, c.xy) * 0.234375f + c.wzyx * 0.5f; break;
   case 15: r = (c + 0.0f) * (c - 0.25f); break;
   case 16: r = c * 0.265625f + float4(uv, 0.0f, 0.125f); break;
   case 17: r = min(c, float4(0.28125f)) + 0.25f; break;
   case 18: r = max(c, float4(0.375f)) * 0.296875f; break;
   case 19: r = c - float4(uv * 0.3125f, 0.5f, 0.3125f); break;
   case 20: r = abs(c - 0.328125f) + float4(uv, uv) * 0.0f; break;
   case 21: r = c * c + 0.34375f; break;
   case 22: r = float4(uv.yx, c.xy) * 0.359375f + c.wzyx * 0.25f; break;
   case 23: r = (c + 0.375f) * (c - 0.375f); break;
   case 24: r = c * 0.390625f + float4(uv, 0.0f, 0.5f); break;
   case 25: r = min(c, float4(0.40625f)) + 0.0f; break;
   case 26: r = max(c, float4(0.125f)) * 0.421875f; break;
   case 27: r = c - float4(uv * 0.4375f, 0.25f, 0.4375f); break;
   case 28: r = abs(c - 0.453125f) + float4(uv, uv) * 0.375f; break;
   case 29: r = c * c + 0.46875f; break;
   case 30: r = float4(uv.yx, c.xy) * 0.484375f + c.wzyx * 0.0f; break;
   case 31: r = (c + 0.125f) * (c - 0.5f); break;
   case 32: r = c * 0.515625f + float4(uv, 0.0f, 0.25f); break;
   case 33: r = min(c, float4(0.53125f)) + 0.375f; break;
   case 34: r = max(c, float4(0.5f)) * 0.546875f; break;
   case 35: r = c - float4(uv * 0.5625f, 0.0f, 0.5625f); break;
   case 36: r = abs(c - 0.578125f) + float4(uv, uv) * 0.125f; break;
   case 37: r = c * c + 0.59375f; break;
   case 38: r = float4(uv.yx, c.xy) * 0.609375f + c.wzyx * 0.375f; break;
   case 39: r = (c + 0.5f) * (c - 0.625f); break;
   case 40: r = c * 0.640625f + float4(uv, 0.0f, 0.0f); break;
   case 41: r = min(c, float4(0.65625f)) + 0.125f; break;
   case 42: r = max(c, float4(0.25f)) * 0.671875f; break;
   case 43: r = c - float4(uv * 0.6875f, 0.375f, 0.6875f); break;
   case 44: r = abs(c - 0.703125f) + float4(uv, uv) * 0.5f; break;
   case 45: r = c * c + 0.71875f; break;
   case 46: r = float4(uv.yx, c.xy) * 0.734375f + c.wzyx * 0.125f; break;
   case 47: r = (c + 0.25f) * (c - 0.75f); break;
   case 48: r = c * 0.765625f + float4(uv, 0.0f, 0.375f); break;
   case 49: r = min(c, float4(0.78125f)) + 0.5f; break;
   case 50: r = max(c, float4(0.0f)) * 0.796875f; break;
   case 51: r = c - float4(uv * 0.8125f, 0.125f, 0.8125f); break;
   default: break;
   }
   if ((st.flags & 1u) != 0u && c.w < 100.0f) {
      r = abs(r * r - float4(c.yx, c.wz) * 0.125f) + float4(0.0625f, 0.125f, 0.1875f, 0.25f);
      r = r * r * 0.5f + c.zwxy * 0.03125f;
   }
   return r;
}
__attribute__((noinline)) static float4 rk21c_mid(float4 c, float2 uv, RK21CState st)
{
   float4 a = c;
   if (c.x > 1.0f) {
      a = float4(a.yx * 0.75f, a.wz) * 0.5f + float4(c.zw, c.xy) * 0.25f;
      a = a * a + 0.015625f;
   }
   return rk21c_blend(a, uv, st);
}
fragment float4 rk21c_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]])
{
   float4 acc = 0;
#pragma clang loop unroll(disable)
   for (int i = 0; i < 4; i++)
      acc += w[i];
   RK21CState st;
   st.mode = (rk21c_word >> 25) & 63u;
   st.flags = rk21c_word & 1u;
   return rk21c_mid(acc, in.uv, st);
}
