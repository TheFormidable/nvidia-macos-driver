// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 22 (kept-buffer port, piece 1, part c): RenderBox's sample_stops_binary shape. A binary search over a device
// buffer of stops through byte cursors: a loop whose pointer phi takes a select of two cursors (the left one or the
// middle one, by the stop the middle reads), the count of stops read from another buffer. The translator makes the
// buffer raw, lowers the phis and the select to byte offsets, and the middle's offset is computed from that count:
// data, so it keeps the buffer a storage-buffer descriptor. The road reads the same, decides it kept and reads it
// through its descriptor (no SPIR-V made).
#include <metal_stdlib>
using namespace metal;
constant uint rk22d_mode [[function_constant(0)]];
struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut rk22d_vs(uint vid [[vertex_id]], constant float2 *p [[buffer(0)]])
{
   VOut o;
   o.pos = float4(p[vid], 0, 1);
   o.uv = p[vid];
   return o;
}
__attribute__((noinline)) static float4 rk22d_search(uint m, device const void *stops, short count, half t)
{
   device const uchar *p = (device const uchar *)stops;
   const uint stride = ((m >> 4) & 1u) ? 8u : 4u;
   short n = count;
   if (n > 1) {
      do {
         const short mid = n >> 1;
         device const uchar *q = p + uint(mid) * stride;
         const half v = *(device const half *)q;
         const bool left = v - t > 0.0h;
         p = left ? p : q;
         n = left ? mid : short(n - mid);
      } while (n > 1);
   }
   return float4(float(*(device const half *)p), float(*(device const half *)(p + 2)), float(t), float(n));
}
fragment float4 rk22d_fs(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], constant short *cnt [[buffer(1)]],
                         device const void *stops [[buffer(3)]])
{
   return rk22d_search(rk22d_mode, stops, cnt[0], half(w[0].x));
}
